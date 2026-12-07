#pragma once
#include <fstream>
#include <string>
#include <iostream>
#include <unordered_map>
#include <cstdlib>
#include "../Offsets/Offsets.h"

/*
 *  Minimal JSON parser for offsets.json
 *  Expects a flat { "key": "0xHEX", ... } structure.
 *  No external dependencies — just parses the simple key-value pairs.
 */

namespace OffsetLoader {

    static std::unordered_map<std::string, std::string> ParseJson(const std::string& raw)
    {
        std::unordered_map<std::string, std::string> map;
        size_t pos = 0;

        auto skip_ws = [&]() {
            while (pos < raw.size() && (raw[pos] == ' ' || raw[pos] == '\t' || raw[pos] == '\n' || raw[pos] == '\r'))
                ++pos;
        };

        auto read_string = [&]() -> std::string {
            skip_ws();
            if (pos >= raw.size() || raw[pos] != '"') return {};
            ++pos;
            std::string s;
            while (pos < raw.size() && raw[pos] != '"') {
                if (raw[pos] == '\\' && pos + 1 < raw.size()) { ++pos; }
                s += raw[pos++];
            }
            if (pos < raw.size()) ++pos; // skip closing quote
            return s;
        };

        skip_ws();
        if (pos < raw.size() && raw[pos] == '{') ++pos;

        while (pos < raw.size()) {
            skip_ws();
            if (raw[pos] == '}') break;
            if (raw[pos] == ',') { ++pos; continue; }

            std::string key = read_string();
            skip_ws();
            if (pos < raw.size() && raw[pos] == ':') ++pos;
            std::string val = read_string();

            if (!key.empty())
                map[key] = val;
        }

        return map;
    }

    static uintptr_t HexToPtr(const std::string& hex)
    {
        return (uintptr_t)strtoull(hex.c_str(), nullptr, 16);
    }

    static bool Apply(const std::unordered_map<std::string, std::string>& map, const std::string& key, uintptr_t& target)
    {
        auto it = map.find(key);
        if (it == map.end()) return false;
        target = HexToPtr(it->second);
        return true;
    }

    inline bool Load(const std::string& path = "offsets.json")
    {
        std::ifstream file(path);
        if (!file.is_open()) {
            std::cerr << "[!] Could not open " << path << " — using compiled defaults.\n";
            return false;
        }

        std::string raw((std::istreambuf_iterator<char>(file)),
                         std::istreambuf_iterator<char>());
        file.close();

        auto m = ParseJson(raw);
        if (m.empty()) {
            std::cerr << "[!] offsets.json parsed but empty — using defaults.\n";
            return false;
        }

        int count = 0;
        auto try_apply = [&](const char* name, uintptr_t& field) {
            if (Apply(m, name, field)) ++count;
        };

        try_apply("UWorld",            Offsets::UWorld);
        try_apply("GameInstance",      Offsets::GameInstance);
        try_apply("GameState",         Offsets::GameState);
        try_apply("LocalPlayerArray",  Offsets::LocalPlayerArray);
        try_apply("PlayerController",  Offsets::PlayerController);
        try_apply("APawn",             Offsets::APawn);
        try_apply("RootComponent",     Offsets::RootComponent);
        try_apply("RelativeLocation",  Offsets::RelativeLocation);
        try_apply("CameraManager",     Offsets::CameraManager);
        try_apply("CameraPrivate",     Offsets::CameraPrivate);
        try_apply("PlayerStateArray",  Offsets::PlayerStateArray);
        try_apply("SpawnedCharacter",  Offsets::SpawnedCharacter);
        try_apply("PawnPrivate",       Offsets::PawnPrivate);
        try_apply("DamageHandler",     Offsets::DamageHandler);
        try_apply("Health",            Offsets::Health);
        try_apply("WasAlly",           Offsets::WasAlly);

        std::cout << "[+] Loaded " << count << " offsets from " << path << "\n";
        return true;
    }
}
