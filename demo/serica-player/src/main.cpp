// Local Serica (GPL-3.0-or-later) try-out harness for yu-emote.
// Renders a YU-RIS E-mote PSB (v2 sample in particular) to PNG with Serica's
// CPU compositor. This file is GPL-3.0-or-later because it links Serica.
#include <serica/motion.hpp>
#include <serica/psb_gpu_frame.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

std::vector<std::uint8_t> read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + path);
    in.seekg(0, std::ios::end);
    const auto size = in.tellg();
    in.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    if (!bytes.empty()) in.read(reinterpret_cast<char*>(bytes.data()), size);
    if (!in) throw std::runtime_error("cannot read " + path);
    return bytes;
}

std::uint32_t crc32(const std::uint8_t* data, std::size_t size) {
    static std::uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (std::uint32_t n = 0; n < 256; ++n) {
            std::uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[n] = c;
        }
        ready = true;
    }
    std::uint32_t c = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < size; ++i) c = table[(c ^ data[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

std::uint32_t adler32(const std::uint8_t* data, std::size_t size) {
    std::uint32_t a = 1, b = 0;
    for (std::size_t i = 0; i < size; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

void put_be32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(std::uint8_t(v >> 24));
    out.push_back(std::uint8_t(v >> 16));
    out.push_back(std::uint8_t(v >> 8));
    out.push_back(std::uint8_t(v));
}

void write_chunk(std::vector<std::uint8_t>& out, const char type[4],
                 const std::vector<std::uint8_t>& data) {
    put_be32(out, static_cast<std::uint32_t>(data.size()));
    const auto begin = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    const std::uint32_t crc = crc32(out.data() + begin, out.size() - begin);
    put_be32(out, crc);
}

// Minimal PNG encoder: stored (uncompressed) deflate blocks, filter 0.
void write_png(const std::string& path, const std::vector<std::uint8_t>& rgba,
               unsigned width, unsigned height) {
    const std::size_t row = std::size_t(width) * 4;
    std::vector<std::uint8_t> raw;
    raw.reserve((row + 1) * height);
    for (unsigned y = 0; y < height; ++y) {
        raw.push_back(0);
        raw.insert(raw.end(), rgba.begin() + y * row, rgba.begin() + (y + 1) * row);
    }
    std::vector<std::uint8_t> zlib{0x78, 0x01};
    std::size_t offset = 0;
    while (offset < raw.size() || raw.empty()) {
        const std::size_t count = std::min<std::size_t>(65535, raw.size() - offset);
        const bool final = offset + count >= raw.size();
        zlib.push_back(final ? 1 : 0);
        zlib.push_back(std::uint8_t(count));
        zlib.push_back(std::uint8_t(count >> 8));
        zlib.push_back(std::uint8_t(~count));
        zlib.push_back(std::uint8_t((~count) >> 8));
        zlib.insert(zlib.end(), raw.begin() + offset, raw.begin() + offset + count);
        offset += count;
        if (raw.empty()) break;
    }
    put_be32(zlib, adler32(raw.data(), raw.size()));

    std::vector<std::uint8_t> png{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<std::uint8_t> ihdr;
    put_be32(ihdr, width);
    put_be32(ihdr, height);
    ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});
    write_chunk(png, "IHDR", ihdr);
    write_chunk(png, "IDAT", zlib);
    write_chunk(png, "IEND", {});

    std::ofstream out(path, std::ios::binary);
    if (!out) throw std::runtime_error("cannot open output " + path);
    out.write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()));
    if (!out) throw std::runtime_error("cannot write " + path);
}

std::uint32_t parse_seed(const std::string& text) {
    return static_cast<std::uint32_t>(std::stoull(text, nullptr, 0));
}

} // namespace

int main(int argc, char** argv) {
    try {
        std::string psb, out;
        std::optional<std::uint32_t> seed;
        std::string timeline;
        std::map<std::string, float> variables;
        double ticks = 0;
        unsigned width = 0, height = 0;
        float scale = 1.0f;
        float coord_x = 0, coord_y = 0;
        bool info = false, no_base = false, serial = false, debug_bounds = false, plan_bounds = false;

        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            auto next = [&](const char* what) -> std::string {
                if (++i >= argc) throw std::runtime_error(std::string(what) + " needs a value");
                return argv[i];
            };
            if (arg == "--psb") psb = next("--psb");
            else if (arg == "--out") out = next("--out");
            else if (arg == "--seed") seed = parse_seed(next("--seed"));
            else if (arg == "--timeline") timeline = next("--timeline");
            else if (arg == "--ticks") ticks = std::stod(next("--ticks"));
            else if (arg == "--scale") scale = std::stof(next("--scale"));
            else if (arg == "--coord") {
                const auto text = next("--coord");
                const auto comma = text.find(',');
                if (comma == std::string::npos) throw std::runtime_error("--coord needs X,Y");
                coord_x = std::stof(text.substr(0, comma));
                coord_y = std::stof(text.substr(comma + 1));
            } else if (arg == "--canvas") {
                const auto text = next("--canvas");
                const auto x = text.find('x');
                if (x == std::string::npos) throw std::runtime_error("--canvas needs WxH");
                width = static_cast<unsigned>(std::stoul(text.substr(0, x)));
                height = static_cast<unsigned>(std::stoul(text.substr(x + 1)));
            } else if (arg == "--var") {
                const auto text = next("--var");
                const auto eq = text.find('=');
                if (eq == std::string::npos) throw std::runtime_error("--var needs NAME=VALUE");
                variables[text.substr(0, eq)] = std::stof(text.substr(eq + 1));
            } else if (arg == "--info") info = true;
            else if (arg == "--no-base") no_base = true;
            else if (arg == "--serial") serial = true;
            else if (arg == "--debug-bounds") debug_bounds = true;
            else if (arg == "--plan-bounds") plan_bounds = true;
            else throw std::runtime_error("unknown argument " + arg);
        }
        if (psb.empty()) throw std::runtime_error("usage: serica-render --psb MODEL.psb [--out frame.png] ...");

        serica::PsbParseOptions options;
        options.crypt_seed = seed;
        options.accept_mdf = true;
        auto model = std::make_shared<serica::PsbModel>(serica::read_psb_model(read_file(psb), options));
        if (!width) width = static_cast<unsigned>(model->screen.width ? model->screen.width : 800);
        if (!height) height = static_cast<unsigned>(model->screen.height ? model->screen.height : 1080);

        std::cout << "screen=" << model->screen.width << "x" << model->screen.height
                  << " origin=(" << model->screen.origin_x << "," << model->screen.origin_y << ")"
                  << " scale=" << model->scale
                  << " clear=" << int(model->clear_color[0]) << "," << int(model->clear_color[1])
                  << "," << int(model->clear_color[2]) << "," << int(model->clear_color[3])
                  << " base_motion=\"" << model->base_motion << "\""
                  << " chara=\"" << model->base_chara << "\""
                  << " timelines=" << model->timelines.size()
                  << " archives=" << model->archives.size() << "\n";
        if (info) {
            for (const auto& t : model->timelines) {
                std::cout << "  timeline \"" << t.label << "\" last=" << t.last_time
                          << " loop=" << t.loop_begin << ".." << t.loop_end
                          << " tracks=" << t.variables.size() << "\n";
            }
            for (const auto& [name, atlas] : model->sources) {
                const auto& tex = atlas.texture;
                std::cout << "  atlas " << name << " " << tex.width << "x" << tex.height
                          << " type=" << tex.type << " rgba=" << tex.rgba.size()
                          << " bc3=" << tex.bc3.size() << " icons=" << atlas.icons.size() << "\n";
            }
        }

        auto producer = serica::make_psb_surface_producer(model, [] { return std::uint32_t{0}; });
        producer->set_framebuffer_size(width, height);
        auto* player = producer->player();
        if (!player) throw std::runtime_error("no player");
        player->show();
        if (!timeline.empty()) {
            player->playTimeline(timeline.c_str(), 0);
        } else if (no_base) {
            player->stopTimeline("");
        }
        for (const auto& [name, value] : variables)
            player->setVariable(name.c_str(), value, 0, 0);
        if (scale != 1.0f) player->setScale(scale, 0, 0);
        if (coord_x != 0 || coord_y != 0) player->setCoord(coord_x, coord_y, 0, 0);
        producer->progress(0);

        double remaining = ticks;
        while (remaining > 1.1) {
            producer->progress(1.0f);
            remaining -= 1.0;
        }
        producer->progress(static_cast<float>(remaining));

        if (plan_bounds) {
            serica::psb::Pose pose;
            for (std::uint32_t i = 0; i < player->countVariables(); ++i) {
                const auto name = player->getVariableLabelAt(i);
                if (name) pose.variables[*name] = player->getVariable(name->c_str());
            }
            player->getCoord(pose.x, pose.y);
            pose.scale = player->getScale();
            pose.rot = player->getRot();
            pose.grayscale = player->getGrayscale();
            const auto color = player->getColor();
            pose.color = {float((color >> 24) & 255), float((color >> 16) & 255),
                          float((color >> 8) & 255), float(color & 255)};
            const auto plan = serica::psb::prepare_gpu_frame(model, pose, width, height);
            double min_x = 1e9, min_y = 1e9, max_x = -1e9, max_y = -1e9;
            for (const auto& mesh : plan.meshes) {
                for (const auto& v : mesh.vertices) {
                    min_x = std::min(min_x, v.x); max_x = std::max(max_x, v.x);
                    min_y = std::min(min_y, v.y); max_y = std::max(max_y, v.y);
                }
            }
            std::cout << "plan meshes=" << plan.meshes.size() << " ops=" << plan.ops.size()
                      << " screen_bounds=(" << min_x << "," << min_y << ")-(" << max_x << "," << max_y << ")"
                      << " model_bounds=(" << min_x - width * 0.5 - pose.x + model->screen.origin_x << ","
                      << min_y - height * 0.5 - pose.y + model->screen.origin_y << ")-("
                      << max_x - width * 0.5 - pose.x + model->screen.origin_x << ","
                      << max_y - height * 0.5 - pose.y + model->screen.origin_y << ")\n";
        }

        std::vector<std::uint8_t> rgba(std::size_t(width) * height * 4);
        serica::MutableRgbaPixels pixels{rgba.data(), rgba.size(), std::size_t(width) * 4, width, height};
        producer->render_surface(pixels);

        // Content bounds and coverage for quick visual sanity checks.
        unsigned min_x = width, min_y = height, max_x = 0, max_y = 0;
        std::uint64_t nonempty = 0;
        for (unsigned y = 0; y < height; ++y) {
            for (unsigned x = 0; x < width; ++x) {
                const auto* p = &rgba[(std::size_t(y) * width + x) * 4];
                if (p[3] != 0) {
                    ++nonempty;
                    min_x = std::min(min_x, x);
                    min_y = std::min(min_y, y);
                    max_x = std::max(max_x, x);
                    max_y = std::max(max_y, y);
                }
            }
        }
        std::cout << "canvas=" << width << "x" << height
                  << " ticks=" << ticks
                  << " alpha_pixels=" << nonempty;
        if (nonempty) std::cout << " alpha_bbox=(" << min_x << "," << min_y << ")-(" << max_x << "," << max_y << ")";
        std::cout << "\n";
        if (debug_bounds) {
            std::cout << "model bounds from metadata: ";
            if (const auto* bounds = model->metadata.find("bounds")) (void)bounds;
            std::cout << "(not evaluated)\n";
        }

        if (!out.empty()) {
            write_png(out, rgba, width, height);
            std::cout << "wrote " << out << "\n";
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "serica-render: " << error.what() << "\n";
        return 1;
    }
}
