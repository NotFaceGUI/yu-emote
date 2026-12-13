//! Brute-force recovery of the single per-game E-mote body key.
//!
//! The body decryptor is an LCG whose only game-specific word is the key.
//! Candidates are rejected by the decrypted PSB header and the first b-tree
//! arrays before a full decrypt and Serica load confirms the hit.
//!
//! This module accepts plain PSB bytes. MDF/LZ4 wrappers must be unwrapped
//! first (a wrapped PSB is not encrypted differently, but the header lives
//! inside the wrapper).
//!
//! The header layout, key LCG and candidate filter are ported from the
//! project's previous MPL-2.0 `eluna` vendor (see `NOTICE`).

use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};

const PSB_SIGNATURE: u32 = 0x0042_5350;
const PSB_TYPE_OBJECT: u8 = 0x21;
const PSB_TYPE_INTEGER_ARRAY_N: u8 = 0x0c;
const PSB_FLAG_HEADER_ENCRYPTED: u16 = 0x0001;
const PSB_FLAG_BODY_ENCRYPTED: u16 = 0x0002;
const PSB_HEADER_FIXED_SIZE_V2: usize = 0x28;
const PSB_HEADER_ENCRYPTED_BYTES_V2: usize = 0x20;
const PSB_HEADER_ENCRYPTED_BYTES_V3: usize = 0x24;

const EMOTE_KEY0: u32 = 0x075B_CD15;
const EMOTE_KEY1: u32 = 0x159A_55E5;
const EMOTE_KEY2: u32 = 0x1F12_3BB5;

/// One key-search range and thread budget.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct KeySearchOptions {
    /// Inclusive first candidate.
    pub start_key: u32,
    /// Inclusive last candidate.
    pub end_key: u32,
    /// Worker count; `0` uses the available parallelism.
    pub threads: usize,
}

impl Default for KeySearchOptions {
    fn default() -> Self {
        Self {
            start_key: 0,
            end_key: u32::MAX,
            threads: 0,
        }
    }
}

/// Recovered key and work performed.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct KeySearchResult {
    /// Recovered per-game key.
    pub key: u32,
    /// Candidates examined (sum over workers).
    pub tested_keys: u64,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum SearchError {
    InvalidSignature,
    UnexpectedEof,
    InvalidRange,
}

impl std::fmt::Display for SearchError {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        formatter.write_str(match self {
            Self::InvalidSignature => "not a PSB file (bad signature)",
            Self::UnexpectedEof => "truncated PSB header",
            Self::InvalidRange => "start key is greater than end key",
        })
    }
}

impl std::error::Error for SearchError {}

#[derive(Debug, Clone, Copy)]
struct Header {
    version: u16,
    flags: u16,
    name_offset: u32,
    string_offset: u32,
    string_data_offset: u32,
    resource_offset: u32,
    resource_length_offset: u32,
    resource_data_offset: u32,
    root_offset: u32,
    extra: Option<u32>,
}

impl Header {
    fn read(data: &[u8]) -> Result<Self, SearchError> {
        if data.len() < PSB_HEADER_FIXED_SIZE_V2 {
            return Err(SearchError::UnexpectedEof);
        }
        if u32::from_le_bytes([data[0], data[1], data[2], data[3]]) != PSB_SIGNATURE {
            return Err(SearchError::InvalidSignature);
        }
        let u16_at = |offset| u16::from_le_bytes([data[offset], data[offset + 1]]);
        let u32_at = |offset| {
            u32::from_le_bytes([
                data[offset],
                data[offset + 1],
                data[offset + 2],
                data[offset + 3],
            ])
        };
        let version = u16_at(4);
        Ok(Self {
            version,
            flags: u16_at(6),
            // 0x08 is the header length; the offset table starts at 0x0c.
            name_offset: u32_at(12),
            string_offset: u32_at(16),
            string_data_offset: u32_at(20),
            resource_offset: u32_at(24),
            resource_length_offset: u32_at(28),
            resource_data_offset: u32_at(32),
            root_offset: u32_at(36),
            extra: (version >= 3 && data.len() >= 0x2c).then(|| u32_at(40)),
        })
    }

    fn has_encryption_flag(self) -> bool {
        self.flags & (PSB_FLAG_HEADER_ENCRYPTED | PSB_FLAG_BODY_ENCRYPTED) != 0
    }

    fn offsets_valid(self, data: &[u8]) -> bool {
        let limit = data.len() as u64;
        [
            self.name_offset,
            self.string_offset,
            self.string_data_offset,
            self.resource_offset,
            self.resource_length_offset,
            self.resource_data_offset,
            self.root_offset,
        ]
        .into_iter()
        .all(|offset| u64::from(offset) <= limit)
    }
}

struct Decryptor {
    state: [u32; 6],
}

impl Decryptor {
    fn new(key: u32) -> Self {
        Self {
            state: [EMOTE_KEY0, EMOTE_KEY1, EMOTE_KEY2, key, 0, 0],
        }
    }

    fn decrypt(&mut self, data: &mut [u8]) {
        for byte in data {
            if self.state[4] == 0 {
                let v5 = self.state[3];
                let v6 = self.state[0] ^ self.state[0].wrapping_shl(11);
                self.state[0] = self.state[1];
                self.state[1] = self.state[2];
                let eax = v6 ^ v5 ^ ((v6 ^ (v5 >> 11)) >> 8);
                self.state[2] = v5;
                self.state[3] = eax;
                self.state[4] = eax;
            }
            *byte ^= self.state[4] as u8;
            self.state[4] >>= 8;
        }
    }
}

fn adler32(bytes: &[u8]) -> u32 {
    const MOD: u32 = 65_521;
    let mut a: u32 = 1;
    let mut b: u32 = 0;
    for byte in bytes {
        a = (a + u32::from(*byte)) % MOD;
        b = (b + a) % MOD;
    }
    (b << 16) | a
}

fn root_is_plain_object(data: &[u8], header: Header) -> bool {
    data.get(header.root_offset as usize) == Some(&PSB_TYPE_OBJECT)
}

fn full_check(data: &[u8], key: u32) -> bool {
    let Some(plain) = decrypt_file(data, key) else {
        return false;
    };
    serica_sys::Model::load(&plain, None, false).is_ok()
}

/// Decrypt a PSB copy with `key`; `None` when the header/range is malformed.
pub fn decrypt_file(data: &[u8], key: u32) -> Option<Vec<u8>> {
    let mut header = Header::read(data).ok()?;
    let mut cipher = Decryptor::new(key);
    let mut out = data.to_vec();
    if header.flags & PSB_FLAG_HEADER_ENCRYPTED != 0 {
        let length = if header.version >= 3 {
            PSB_HEADER_ENCRYPTED_BYTES_V3
        } else {
            PSB_HEADER_ENCRYPTED_BYTES_V2
        };
        cipher.decrypt(out.get_mut(8..8 + length)?);
        header = Header::read(&out).ok()?;
        if !header.offsets_valid(&out) {
            return None;
        }
    }
    if (header.flags & PSB_FLAG_BODY_ENCRYPTED) != 0 || !root_is_plain_object(&out, header) {
        let start = header.name_offset as usize;
        let end = header.resource_offset as usize;
        if start > end || end > out.len() {
            return None;
        }
        cipher.decrypt(&mut out[start..end]);
    }
    Some(out)
}

fn fast_check(data: &[u8], key: u32) -> bool {
    let Ok(header) = Header::read(data) else {
        return false;
    };
    let mut cipher = Decryptor::new(key);
    if header.flags & PSB_FLAG_HEADER_ENCRYPTED != 0 {
        let length = if header.version >= 3 {
            PSB_HEADER_ENCRYPTED_BYTES_V3
        } else {
            PSB_HEADER_ENCRYPTED_BYTES_V2
        };
        let end = 8 + length;
        let Some(header_bytes) = data.get(..end) else {
            return false;
        };
        let mut decoded = header_bytes.to_vec();
        cipher.decrypt(&mut decoded[8..end]);
        let Ok(decoded_header) = Header::read(&decoded) else {
            return false;
        };
        if !decoded_header.offsets_valid(data) {
            return false;
        }
        if decoded_header.version == 3 {
            let Some(stored) = decoded_header.extra else {
                return false;
            };
            let Some(fields) = decoded.get(0x08..0x28) else {
                return false;
            };
            if adler32(fields) != stored {
                return false;
            }
        }
        // A valid v3 header checksum is already a strong 32-bit filter; fall
        // through to the full check on the same key.
        return true;
    }
    if !header.offsets_valid(data)
        || !header.has_encryption_flag() && root_is_plain_object(data, header)
    {
        return false;
    }
    let start = header.name_offset as usize;
    let end = header.resource_offset as usize;
    if start >= end || end > data.len() {
        return false;
    }
    let sample_len = (end - start).min(512);
    if sample_len < 4 {
        return false;
    }
    let mut sample = [0u8; 512];
    sample[..sample_len].copy_from_slice(&data[start..start + sample_len]);
    cipher.decrypt(&mut sample[..sample_len]);
    if !looks_like_body_prefix(&sample[..sample_len], end - start) {
        return false;
    }
    let root = header.root_offset as usize;
    if root >= start && root < start + sample_len && sample[root - start] != PSB_TYPE_OBJECT {
        return false;
    }
    true
}

#[derive(Debug, Clone, Copy)]
struct ArrayPrefix {
    length: u64,
    item_size: u8,
    total_size: usize,
}

fn looks_like_body_prefix(sample: &[u8], body_len: usize) -> bool {
    let Some(first) = array_prefix(sample, 0, body_len) else {
        return false;
    };
    if first.length == 0 || first.length > 1_000_000 || !(1..=4).contains(&first.item_size) {
        return false;
    }
    if first.total_size < sample.len() {
        let Some(second) = array_prefix(sample, first.total_size, body_len) else {
            return false;
        };
        if second.length == 0 || second.length > 8_000_000 || !(1..=4).contains(&second.item_size) {
            return false;
        }
        let third_offset = first.total_size + second.total_size;
        if third_offset < sample.len() {
            let Some(third) = array_prefix(sample, third_offset, body_len) else {
                return false;
            };
            if third.length == 0 || third.length > 1_000_000 || !(1..=4).contains(&third.item_size)
            {
                return false;
            }
        }
    }
    true
}

fn array_prefix(sample: &[u8], offset: usize, max_total: usize) -> Option<ArrayPrefix> {
    let length_type = *sample.get(offset)?;
    if !(PSB_TYPE_INTEGER_ARRAY_N + 1..=PSB_TYPE_INTEGER_ARRAY_N + 8).contains(&length_type) {
        return None;
    }
    let length_size = (length_type - PSB_TYPE_INTEGER_ARRAY_N) as usize;
    let length_start = offset + 1;
    let item_offset = length_start + length_size;
    let item_type = *sample.get(item_offset)?;
    if !(PSB_TYPE_INTEGER_ARRAY_N + 1..=PSB_TYPE_INTEGER_ARRAY_N + 8).contains(&item_type) {
        return None;
    }
    let item_size = item_type - PSB_TYPE_INTEGER_ARRAY_N;
    let length = read_partial_u64(sample, length_start, length_size)?;
    let payload = usize::try_from(length)
        .ok()?
        .checked_mul(item_size as usize)?;
    let total_size = 1 + length_size + 1 + payload;
    (total_size <= max_total).then_some(ArrayPrefix {
        length,
        item_size,
        total_size,
    })
}

fn read_partial_u64(sample: &[u8], offset: usize, size: usize) -> Option<u64> {
    if size > 8 || offset + size > sample.len() {
        return None;
    }
    let mut bytes = [0u8; 8];
    bytes[..size].copy_from_slice(&sample[offset..offset + size]);
    Some(u64::from_le_bytes(bytes))
}

/// Whether the PSB header/root requires a body key.
pub fn is_encrypted(data: &[u8]) -> bool {
    match Header::read(data) {
        Ok(header) => header.has_encryption_flag() || !root_is_plain_object(data, header),
        Err(_) => false,
    }
}

/// Search `options.start_key..=options.end_key` for a key that decrypts and
/// loads `data`.
pub fn search_emote_key(
    data: &[u8],
    options: KeySearchOptions,
) -> Result<Option<KeySearchResult>, Box<dyn std::error::Error>> {
    if options.start_key > options.end_key {
        return Err(SearchError::InvalidRange.into());
    }
    let header = Header::read(data)?;
    if !header.has_encryption_flag() && root_is_plain_object(data, header) {
        return Ok(None);
    }

    let available = std::thread::available_parallelism()
        .map(std::num::NonZeroUsize::get)
        .unwrap_or(1);
    let workers = if options.threads == 0 {
        available
    } else {
        options.threads
    }
    .max(1);
    let start = u64::from(options.start_key);
    let end = u64::from(options.end_key);
    let total = end - start + 1;
    let workers = workers
        .min(usize::try_from(total).unwrap_or(usize::MAX))
        .max(1);
    let chunk = total.div_ceil(workers as u64);

    let found = AtomicBool::new(false);
    let found_key = AtomicU32::new(0);
    let tested = std::sync::atomic::AtomicU64::new(0);
    std::thread::scope(|scope| {
        for worker in 0..workers {
            let worker_start = start + chunk * worker as u64;
            if worker_start > end {
                break;
            }
            let worker_end = (worker_start + chunk).min(end + 1);
            let found = &found;
            let found_key = &found_key;
            let tested = &tested;
            scope.spawn(move || {
                let mut count = 0u32;
                let mut key = worker_start;
                while key < worker_end {
                    if count & 0x3fff == 0 && found.load(Ordering::Relaxed) {
                        break;
                    }
                    let candidate = key as u32;
                    if fast_check(data, candidate) && full_check(data, candidate) {
                        found_key.store(candidate, Ordering::Relaxed);
                        found.store(true, Ordering::Release);
                        count += 1;
                        break;
                    }
                    count += 1;
                    key += 1;
                }
                tested.fetch_add(u64::from(count), Ordering::Relaxed);
            });
        }
    });

    if found.load(Ordering::Acquire) {
        Ok(Some(KeySearchResult {
            key: found_key.load(Ordering::Relaxed),
            tested_keys: tested.load(Ordering::Relaxed),
        }))
    } else {
        Ok(None)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn header(version: u16, flags: u16, root: u32) -> Vec<u8> {
        let mut bytes = vec![0u8; 0x38];
        bytes[0..4].copy_from_slice(&PSB_SIGNATURE.to_le_bytes());
        bytes[4..6].copy_from_slice(&version.to_le_bytes());
        bytes[6..8].copy_from_slice(&flags.to_le_bytes());
        bytes[8..12].copy_from_slice(&0x38u32.to_le_bytes());
        bytes[12..16].copy_from_slice(&0x38u32.to_le_bytes());
        bytes[36..40].copy_from_slice(&root.to_le_bytes());
        bytes
    }

    #[test]
    fn reads_v4_offset_table() {
        let data = header(4, 0, 0x38);
        let parsed = Header::read(&data).unwrap();
        assert_eq!(parsed.version, 4);
        assert_eq!(parsed.name_offset, 0x38);
        assert_eq!(parsed.root_offset, 0x38);
    }

    #[test]
    fn plain_root_is_not_encrypted() {
        let mut data = header(2, 0, 0x30);
        data[0x30] = PSB_TYPE_OBJECT;
        assert!(!is_encrypted(&data));
    }

    #[test]
    fn decryptor_round_trips_its_keystream() {
        let mut plain = vec![0x5au8; 4096];
        let original = plain.clone();
        Decryptor::new(0x1750_58c9).decrypt(&mut plain);
        assert_ne!(plain, original);
        Decryptor::new(0x1750_58c9).decrypt(&mut plain);
        assert_eq!(plain, original);
    }

    #[test]
    fn decrypt_file_restores_the_body_range() {
        let key = 0x1750_58c9;
        let mut data = header(2, PSB_FLAG_BODY_ENCRYPTED, 0x28);
        data.resize(0x40, 0);
        data[12..16].copy_from_slice(&0x28u32.to_le_bytes()); // names
        data[24..28].copy_from_slice(&0x38u32.to_le_bytes()); // resource data
        data[36..40].copy_from_slice(&0x28u32.to_le_bytes()); // root
        data[0x28..0x38].copy_from_slice(&[1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16]);
        let original = data.clone();
        Decryptor::new(key).decrypt(&mut data[0x28..0x38]);
        let plain = decrypt_file(&data, key).expect("decrypt");
        assert_eq!(plain[0x28..0x38], original[0x28..0x38]);
    }
}
