#include "quantum_dobutsu/try_proof.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace quantum;

constexpr std::size_t kRecordsPerShard = 32768;

struct Decision {
    PositionKey key;
    std::uint8_t move;
};

PositionKey pack_normalized(const Position& normalized) {
    std::uint64_t words[2]{};
    for (unsigned origin = 0; origin < 2; ++origin) {
        for (unsigned slot = 0; slot < 4; ++slot) {
            const unsigned roles = (normalized.candidates[origin] >> (slot * 4)) & 15U;
            const unsigned descriptor = (normalized.pieces[origin * 4 + slot] << 4) | roles;
            words[origin] |= std::uint64_t(descriptor) << (slot * 10);
        }
    }
    return {words[0], words[1]};
}

void write_varint(std::ostream& file, std::uint64_t value) {
    while (value >= 128) {
        file.put(static_cast<char>((value & 127U) | 128U));
        value >>= 7;
    }
    file.put(static_cast<char>(value));
}

std::ofstream open_output(const std::filesystem::path& path) {
    std::ofstream file;
    file.exceptions(std::ios::badbit | std::ios::failbit);
    file.open(path, std::ios::binary);
    return file;
}

void write_shard(const std::filesystem::path& path,
                 const std::vector<Decision>& records,
                 std::size_t start,
                 std::size_t end) {
    auto file = open_output(path);
    file.write("QDP1", 4);
    write_varint(file, end - start);
    std::uint64_t previous_first = 0;
    while (start < end) {
        const auto first = records[start].key.first;
        auto next_group = start + 1;
        while (next_group < end && records[next_group].key.first == first) {
            ++next_group;
        }
        write_varint(file, first - previous_first);
        write_varint(file, next_group - start);
        std::uint64_t previous_second = 0;
        for (auto index = start; index < next_group; ++index) {
            const auto& record = records[index];
            write_varint(file, record.key.second - previous_second);
            file.put(static_cast<char>(record.move));
            previous_second = record.key.second;
        }
        previous_first = first;
        start = next_group;
    }
    file.close();
}

} // namespace

int main(int argc, char** argv) try {
    using namespace quantum;

    std::unique_ptr<AssignmentVerifier> reference;
    std::string web_output_dir;
    std::vector<std::string> positional;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--explicit-assignments") {
            reference = std::make_unique<AssignmentVerifier>();
        } else if (arg == "--export-web" && i + 1 < argc) {
            web_output_dir = argv[++i];
        } else {
            positional.push_back(arg);
        }
    }
    if (positional.empty() || positional.size() > 2) {
        std::cerr << "Usage: verify_try_proof PROOF [CACHE_BITS] [--explicit-assignments] "
                     "[--export-web DIR]\n";
        return 2;
    }

    const unsigned bits = positional.size() == 2 ? static_cast<unsigned>(std::stoul(positional[1])) : 24U;
    if (bits < 8 || bits > 28) {
        throw std::runtime_error("Unsupported cache size (expected 8..28)");
    }

    initialize_tables();
    std::ifstream input(positional[0], std::ios::binary);
    std::string header;
    if (!std::getline(input, header)) {
        throw std::runtime_error("Empty proof file");
    }

    std::istringstream hs(header);
    std::string magic;
    std::string rule_str;
    std::string side_str;
    if (!(hs >> magic >> rule_str >> side_str) || magic != "QDO_TRY_2" || side_str != "FIRST") {
        throw std::runtime_error("Invalid try proof header: " + header);
    }
    const TryRule rule = parse_try_rule(rule_str);

    CaptureDepths cache(bits);
    std::vector<Decision> records;
    if (!web_output_dir.empty()) {
        records.reserve(std::filesystem::file_size(positional[0]));
    }

    std::uint64_t moves = 0;
    std::uint64_t captures = 0;
    std::uint64_t tries = 0;
    std::uint64_t edges = 0;
    auto read_move = [&](const Position& normalized, std::span<const Successor>) {
        const int move = input.get();
        if (move == EOF) {
            throw std::runtime_error("Missing strategy byte");
        }
        ++moves;
        if (!web_output_dir.empty()) {
            records.push_back({pack_normalized(normalized), static_cast<std::uint8_t>(move)});
        }
        return static_cast<std::size_t>(move);
    };

    const unsigned bound = check_try_strategy(initial_position(),
                                              true,
                                              rule,
                                              cache,
                                              read_move,
                                              edges,
                                              captures,
                                              tries,
                                              true,
                                              reference.get());
    if (input.peek() != EOF) {
        throw std::runtime_error("Unconsumed strategy bytes");
    }

    std::cout << "VERIFIED FIRST_WIN rule=" << try_rule_name(rule)
              << " strategy_moves=" << moves
              << " nonterminal_states=" << cache.count
              << " checked_edges=" << edges
              << " capture_leaves=" << captures
              << " try_leaves=" << tries
              << " max_plies=" << bound
              << " rules=" << (reference ? "explicit_assignments" : "native") << '\n';

    if (!web_output_dir.empty()) {
        const auto opening = records.front();
        if (!(opening.key == strategy_key(initial_position()))) {
            throw std::runtime_error("Opening key mismatch");
        }
        std::sort(records.begin(), records.end(), [](const Decision& a, const Decision& b) {
            return a.key < b.key;
        });
        for (std::size_t i = 1; i < records.size(); ++i) {
            if (records[i].key == records[i - 1].key) {
                throw std::runtime_error("Duplicate claimant position");
            }
        }
        const std::filesystem::path output(web_output_dir);
        std::filesystem::create_directories(output);
        auto directory = open_output(output / "directory.js");
        directory << "// Generated from verified " << try_rule_name(rule) << " try-rule proof.\n"
                  << "export const opening = [" << opening.key.first << ", " << opening.key.second
                  << ", " << unsigned(opening.move) << "];\n"
                  << "export const multiChoices = new Map();\n"
                  << "export const shardStarts = [\n";
        std::size_t shard_count = 0;
        for (std::size_t start = 0; start < records.size(); start += kRecordsPerShard) {
            const auto& first = records[start].key;
            directory << "  [" << first.first << ", " << first.second << "],\n";
            std::ostringstream filename;
            filename << std::setw(3) << std::setfill('0') << shard_count++ << ".bin";
            write_shard(output / filename.str(),
                        records,
                        start,
                        std::min(records.size(), start + kRecordsPerShard));
        }
        directory << "];\n";
        directory.close();
        std::cout << "EXPORTED_WEB dir=" << web_output_dir
                  << " decisions=" << records.size()
                  << " shards=" << shard_count << '\n';
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr << "ERROR: " << e.what() << '\n';
    return 1;
}
