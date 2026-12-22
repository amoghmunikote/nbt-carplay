// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Valentin Radu
//
// kombi_list.hpp - the instrument cluster's lists (MOST FBlock CA "KombiMiscFkts", instance 00, device 0101), as
// iDrive's HMI sends them: the steering wheel's phone list, the call screens, the radio's station list, the track skip
// list. Layouts read from HmiMain3D's encoders (CStbKombiMiscFkts: CKIListInfo, CKIListContent, CKIListPosition) and
// checked byte for byte against the HMI's messages in the car traces of 2026-12-03 (nbt_knob --trace --notify CA).
// Car 2026-12-03: a list sent from our own MOST device is shown by the cluster exactly like the HMI's.
//
// One list = three Status messages to the cluster, in the HMI's order, a new list id for every new content:
//   C02 KIListContent (transmission type 1): 00 00 00, the rows, an end row
//       row: [tag u16, 1-based][list id][content type][text format 1][text format 2][text][symbol]
//            content type 01 station-list row, 02 text row, 03 symbol-only row (the skip list's arrows)
//            text format 1: 00 selectable, 01 an information line; text format 2: 01 (02 on the skip list's top row)
//            text: 00, UTF-16BE, 00 00 (the HMI cuts its texts at 25 characters); symbol: 00, 01 previous, 02 next
//       end row: ff ff [list id] ff ff ff 00 00 00 ff
//   C03 KIListPosition: [list id][rows u16][active row u16, 0 none][focus row u16, 0 none]
//       the active row is the station list's mark (the station playing); the HMI marks a new one with two messages,
//       active 0, then the new row
//   C01 KIListInfo (14 bytes): [list id][format][phone][signal u16][00 x6][e3][e4][e5]
//       format: 01 station list, 03 media information / track skip, 08 phone list, 09 call screen, 00 closed
//       phone 01 with a connected phone (the cluster then shows its signal bars), signal its strength
//       e3 03 a selection list, 04 a short information / action list; e4 a variant (call screen: 03 dialling,
//       02 incoming, 01 ended; track skip 04; else 01); e5 02 telephone, 03 entertainment (the symbol top left)
// Closing: an empty C02, C03 of zeros and C01 with format 00 (the signal stays), each with a new list id.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>

namespace kombi {

enum { kMaxChars = 25 };
enum Fkt { kInfo = 0xC01, kContent = 0xC02, kPosition = 0xC03 };

struct Row {
    std::string text;   // UTF-8
    uint8_t ct, tf1, tf2, sym;
};
inline Row textRow(const std::string& t, bool selectable) { Row r = { t, 0x02, (uint8_t)(selectable ? 0 : 1), 0x01, 0 }; return r; }
inline Row stationRow(const std::string& t) { Row r = { t, 0x01, 0x00, 0x01, 0 }; return r; }
inline Row symbolRow(uint8_t sym, uint8_t tf2) { Row r = { "", 0x03, 0x00, tf2, sym }; return r; }

struct Info {
    uint8_t format, phone;
    uint16_t signal;
    uint8_t e3, e4, e5;
};

inline void put16(std::vector<uint8_t>& v, unsigned x) { v.push_back((uint8_t)(x >> 8)); v.push_back((uint8_t)x); }

// UTF-8 to UTF-16BE, at most kMaxChars characters; outside the BMP or broken: '?'
inline void putText(std::vector<uint8_t>& v, const std::string& s) {
    unsigned n = 0;
    for (size_t i = 0; i < s.size() && n < kMaxChars; ++n) {
        const unsigned char c = (unsigned char)s[i];
        unsigned cp = '?', len = 1;
        if (c < 0x80) cp = c;
        else if ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { len = 4; cp = 0; }
        if (i + len > s.size()) len = (unsigned)(s.size() - i);
        for (unsigned k = 1; k < len; ++k) {
            const unsigned char d = (unsigned char)s[i + k];
            if ((d & 0xC0) != 0x80) { len = k; cp = '?'; break; }
            cp = (cp << 6) | (d & 0x3F);
        }
        if (len == 4 || cp == 0 || cp > 0xFFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = '?';
        put16(v, cp);
        i += len;
    }
}

inline std::vector<uint8_t> content(uint8_t id, const std::vector<Row>& rows) {
    std::vector<uint8_t> v(3, 0);
    for (size_t i = 0; i < rows.size(); ++i) {
        const Row& r = rows[i];
        put16(v, (unsigned)(i + 1));
        v.push_back(id); v.push_back(r.ct); v.push_back(r.tf1); v.push_back(r.tf2);
        v.push_back(0);
        putText(v, r.text);
        put16(v, 0);
        v.push_back(r.sym);
    }
    static const uint8_t end[10] = { 0xFF, 0xFF, 0, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0xFF };
    v.insert(v.end(), end, end + 10);
    v[v.size() - 8] = id;
    return v;
}

inline std::vector<uint8_t> position(uint8_t id, unsigned rows, unsigned active, unsigned focus) {
    std::vector<uint8_t> v(1, id);
    put16(v, rows); put16(v, active); put16(v, focus);
    return v;
}

inline std::vector<uint8_t> info(uint8_t id, const Info& i) {
    std::vector<uint8_t> v;
    v.push_back(id); v.push_back(i.format); v.push_back(i.phone);
    put16(v, i.signal);
    v.insert(v.end(), 6, 0);
    v.push_back(i.e3); v.push_back(i.e4); v.push_back(i.e5);
    return v;
}

// the formats the HMI uses (traces 2026-12-03); phone / signal filled in by the caller
inline Info phoneListInfo() { Info i = { 0x08, 0, 0, 0x03, 0x01, 0x02 }; return i; }
inline Info callInfo(uint8_t variant) { Info i = { 0x09, 0, 0, 0x04, variant, 0x02 }; return i; }   // 03 / 02 / 01
inline Info stationListInfo() { Info i = { 0x01, 0, 0, 0x03, 0x01, 0x03 }; return i; }
inline Info skipListInfo() { Info i = { 0x03, 0, 0, 0x04, 0x04, 0x03 }; return i; }
inline Info closedInfo(uint16_t signal) { Info i = { 0, 0, signal, 0, 0, 0 }; return i; }

// A content message of the HMI's (content() above) with every `from` in a row's text replaced by `to` (both ASCII)
// and the list id by `id`. True if a text had it; false also for a message that does not parse, out then unused.
// texts, if given, gets the rows' texts as they came (ASCII, others '?'), for the log.
inline bool renamed(const uint8_t* d, size_t n, uint8_t id, const char* from, const char* to,
                    std::vector<uint8_t>& out, std::string* texts = 0) {
    if (n < 3) return false;
    out.assign(d, d + 3);
    bool found = false;
    size_t i = 3;
    while (i + 3 <= n) {
        const bool end = d[i] == 0xFF && d[i + 1] == 0xFF;
        if (end) {                                   // the end row: the id, then fixed bytes
            const size_t at = out.size();
            out.insert(out.end(), d + i, d + n);
            out[at + 2] = id;
            return found;
        }
        if (i + 7 > n) return false;                 // tag, id, content type, two formats, the text's 00
        out.insert(out.end(), d + i, d + i + 7);
        out[out.size() - 5] = id;
        i += 7;
        std::string t;
        for (; i + 2 <= n && (d[i] || d[i + 1]); i += 2) t += d[i] || d[i + 1] >= 0x80 ? '?' : (char)d[i + 1];
        if (i + 3 > n) return false;                 // the text's end and the symbol
        if (texts) { if (!texts->empty()) *texts += " | "; *texts += t; }
        const size_t hit = t.find(from);
        if (hit == std::string::npos) {
            out.insert(out.end(), d + i - 2 * t.size(), d + i);
        } else {
            found = true;
            const std::string r = t.substr(0, hit) + to + t.substr(hit + std::string(from).size());
            const std::string bytes(reinterpret_cast<const char*>(d + i - 2 * t.size()), 2 * t.size());
            out.insert(out.end(), bytes.begin(), bytes.begin() + 2 * hit);       // what was before stays as sent
            for (size_t k = hit; k < r.size() - (t.size() - hit - std::string(from).size()); ++k) put16(out, (uint8_t)r[k]);
            out.insert(out.end(), bytes.begin() + 2 * (hit + std::string(from).size()), bytes.end());
        }
        out.insert(out.end(), d + i, d + i + 3);     // 00 00, the symbol
        i += 3;
    }
    return false;
}

}  // namespace kombi
