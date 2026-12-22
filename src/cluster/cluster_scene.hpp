// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Valentin Radu. GNU GPL version 3 with the additional permission in NOTICE.md (GPLv3 parts).
//
// cluster_scene.hpp - what nbt_cluster has drawn in the instrument cluster, as the cluster has it, for the web page's
// simulated cluster (nbt_remote, Live view; owner 2026-12-19). Built from the HUDTerminal commands themselves, as they
// go out (send()), so whatever is drawn shows, BMW's pictures, lanes, our arrows, rings, signs, texts:
//   204 visible [inst u16][on]      20E swap [old u16][new u16]: the new one shown in the old one's place
//   220 clear [inst]                21B fill colour, 218 line colour, 219 line width [inst][value]
//   21D polygon [inst][item u16][type: 2 line, 3 filled][n][x i16, y i16] x n: the item replaced
//   C09 circle [inst][item][2][x][y][size]      227 value (BMW's bar) [inst][i32 value][2]
//   210 text [inst][coding: 01 Latin-1 ... 00, 00 UTF-16BE ... 00 00]
// json(): {"seq":N,"kind":K,"inst":{"9":{"v":1,"p":[[type,fill,line,width,x,y,...],...]}},"text":{"2":"..."},
// "bar":{"22":N}} (instances and items in their numbers' order). Pure: no MOST, no files; test_cluster_scene_host.cpp.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <string>
#include <vector>

namespace cscene {

struct Item { int type, fill, line, width; std::vector<int> xy; };
struct Inst {
    bool visible;
    int fill, line, width;
    std::map<unsigned, Item> items;
    Inst() : visible(false), fill(4), line(4), width(1) {}
};

inline unsigned u16(const std::vector<uint8_t>& d, size_t at) { return at + 1 < d.size() ? (unsigned)(d[at] << 8 | d[at + 1]) : 0; }
inline int i16(const std::vector<uint8_t>& d, size_t at) { return (int16_t)u16(d, at); }

inline void utf8(std::string& o, unsigned c) {
    if (c < 0x80) o += (char)c;
    else if (c < 0x800) { o += (char)(0xC0 | c >> 6); o += (char)(0x80 | (c & 0x3F)); }
    else { o += (char)(0xE0 | c >> 12); o += (char)(0x80 | (c >> 6 & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
}
inline std::string jsonText(const std::string& s) {
    std::string o = "\"";
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); o += b; }
        else o += (char)c;
    }
    return o + "\"";
}

class Scene {
public:
    Scene() : seq_(0), dirty_(false) {}
    // one command as it went to the cluster
    void record(uint16_t fkt, const std::vector<uint8_t>& d) {
        if (d.size() < 2) return;
        const unsigned inst = u16(d, 0);
        switch (fkt) {
            case 0x204: if (d.size() >= 3) inst_[inst].visible = d[2] != 0; break;
            case 0x20E: {   // the new one where the old one was
                const unsigned to = u16(d, 2);
                if (d.size() >= 4) { inst_[to].visible = inst_[inst].visible || inst_[to].visible; inst_[inst].visible = false; }
                break;
            }
            case 0x220: inst_[inst].items.clear(); break;
            case 0x21B: if (d.size() >= 3) inst_[inst].fill = d[2]; break;
            case 0x218: if (d.size() >= 3) inst_[inst].line = d[2]; break;
            case 0x219: if (d.size() >= 3) inst_[inst].width = d[2]; break;
            case 0x21D: {
                if (d.size() < 6) return;
                Inst& in = inst_[inst];
                Item it = { d[4], in.fill, in.line, in.width, std::vector<int>() };
                for (size_t k = 0; k < d[5] && 6 + 4 * k + 3 < d.size(); ++k) {
                    it.xy.push_back(i16(d, 6 + 4 * k));
                    it.xy.push_back(i16(d, 8 + 4 * k));
                }
                in.items[u16(d, 2)] = it;
                break;
            }
            case 0xC09: {   // a circle: type 9, its centre and size
                if (d.size() < 11) return;
                Inst& in = inst_[inst];
                Item it = { 9, in.fill, in.line, in.width, std::vector<int>() };
                it.xy.push_back(i16(d, 5)); it.xy.push_back(i16(d, 7)); it.xy.push_back(i16(d, 9));
                in.items[u16(d, 2)] = it;
                break;
            }
            case 0x227: if (d.size() >= 6) bar_[inst] = (int)((unsigned)d[2] << 24 | (unsigned)d[3] << 16 | d[4] << 8 | d[5]); break;
            case 0x210: {
                if (d.size() < 3) return;
                std::string t;
                if (d[2] == 1) { for (size_t k = 3; k < d.size() && d[k]; ++k) utf8(t, d[k]); }
                else for (size_t k = 3; k + 1 < d.size() && (d[k] || d[k + 1]); k += 2) utf8(t, u16(d, k));
                text_[inst] = t;
                break;
            }
            default: return;   // pictures (C05), sizes, the rest: not drawn here
        }
        dirty_ = true;
    }
    // everything: what the cluster shows from us since the start (kind: the page places the areas by it)
    std::string json(const std::string& kind) {
        char b[48];
        snprintf(b, sizeof(b), "{\"seq\":%u,\"kind\":", ++seq_);
        std::string o = b + jsonText(kind) + ",\"inst\":{";
        bool first = true;
        for (std::map<unsigned, Inst>::const_iterator i = inst_.begin(); i != inst_.end(); ++i) {
            if (i->second.items.empty() && !i->second.visible) continue;
            snprintf(b, sizeof(b), "%s\"%u\":{\"v\":%d,\"p\":[", first ? "" : ",", i->first, i->second.visible ? 1 : 0);
            o += b;
            first = false;
            bool f2 = true;
            for (std::map<unsigned, Item>::const_iterator p = i->second.items.begin(); p != i->second.items.end(); ++p) {
                snprintf(b, sizeof(b), "%s[%d,%d,%d,%d", f2 ? "" : ",", p->second.type, p->second.fill, p->second.line,
                         p->second.width);
                o += b;
                f2 = false;
                for (size_t k = 0; k < p->second.xy.size(); ++k) { snprintf(b, sizeof(b), ",%d", p->second.xy[k]); o += b; }
                o += "]";
            }
            o += "]}";
        }
        o += "},\"text\":{";
        first = true;
        for (std::map<unsigned, std::string>::const_iterator t = text_.begin(); t != text_.end(); ++t) {
            snprintf(b, sizeof(b), "%s\"%u\":", first ? "" : ",", t->first);
            o += b + jsonText(t->second);
            first = false;
        }
        o += "},\"bar\":{";
        first = true;
        for (std::map<unsigned, int>::const_iterator v = bar_.begin(); v != bar_.end(); ++v) {
            snprintf(b, sizeof(b), "%s\"%u\":%d", first ? "" : ",", v->first, v->second);
            o += b;
            first = false;
        }
        dirty_ = false;
        return o + "}}";
    }
    bool dirty() const { return dirty_; }

private:
    unsigned seq_;
    bool dirty_;
    std::map<unsigned, Inst> inst_;
    std::map<unsigned, std::string> text_;
    std::map<unsigned, int> bar_;
};

}   // namespace cscene
