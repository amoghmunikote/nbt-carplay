// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Valentin Radu
//
// Host test of kombi_list.hpp: the lists it builds against the HMI's own messages from the car traces of 2026-12-03
// (nbt_knob --trace --notify CA) and against the test list the cluster showed (car 2026-12-03).
//   g++ -std=c++11 -Wall -I. test_kombi_list_host.cpp -o /tmp/tk && /tmp/tk
#include "kombi_list.hpp"
#include <stdio.h>
#include <string.h>

static int g_fail = 0, g_n = 0;

static std::string hex(const std::vector<uint8_t>& v) {
    std::string s;
    char b[3];
    for (size_t i = 0; i < v.size(); ++i) { snprintf(b, sizeof(b), "%02x", v[i]); s += b; }
    return s;
}

static void check(const char* what, const std::vector<uint8_t>& got, const char* want) {
    ++g_n;
    const std::string h = hex(got);
    if (h == want) return;
    ++g_fail;
    printf("FAIL %s\n  got  %s\n  want %s\n", what, h.c_str(), want);
}

int main() {
    using namespace kombi;
    std::vector<Row> r;
    // the HMI's phone list (Bluetooth phone, trace 1, list 02)
    const char* names[9] = { "+40750456696", "Radu, Mircea", "300", "Tati", "Iubi \xe2\x99\xa5", "+40752778542",
                             "0740659895", "0219752", "0219544" };
    for (int i = 0; i < 9; ++i) r.push_back(textRow(names[i], true));
    check("phone list", content(0x02, r),
          "00000000010202000100002b00340030003700350030003400350036003600390036000000000202020001000052006100640075002c0020004d00690072006300650061000000000302020001000033003000300000000004020200010000540061007400690000000005020200010000490075006200690020266500000000060202000100002b00340030003700350032003700370038003500340032000000000702020001000030003700340030003600350039003800390035000000000802020001000030003200310039003700350032000000000902020001000030003200310039003500340034000000ffff02ffffff000000ff");
    Info pi = phoneListInfo(); pi.phone = 1; pi.signal = 2;
    check("phone list info", info(0x02, pi), "0208010002000000000000030102");
    check("phone list position", position(0x02, 9, 0, 1), "02000900000001");
    // dialling (list 06)
    r.clear();
    r.push_back(textRow("+40750456696", false));
    r.push_back(textRow("Dialling number\xe2\x80\xa6", false));
    r.push_back(textRow("Hang up", true));
    check("dialling", content(0x06, r),
          "00000000010602010100002b0034003000370035003000340035003600360039003600000000020602010100004400690061006c006c0069006e00670020006e0075006d00620065007220260000000003060200010000480061006e0067002000750070000000ffff06ffffff000000ff");
    Info ci = callInfo(3); ci.phone = 1; ci.signal = 2;
    check("dialling info", info(0x06, ci), "0609010002000000000000040302");
    check("dialling position", position(0x06, 3, 0, 3), "06000300000003");
    // call ended (list 08)
    r.clear();
    r.push_back(textRow("+40750456696", false));
    r.push_back(textRow("Call ended", false));
    check("call ended", content(0x08, r),
          "00000000010802010100002b003400300037003500300034003500360036003900360000000002080201010000430061006c006c00200065006e006400650064000000ffff08ffffff000000ff");
    // incoming (list 0a)
    r.clear();
    r.push_back(textRow("+40750456696", false));
    r.push_back(textRow("Accept", true));
    r.push_back(textRow("Reject", true));
    check("incoming", content(0x0a, r),
          "00000000010a02010100002b0034003000370035003000340035003600360039003600000000020a0200010000410063006300650070007400000000030a0200010000520065006a006500630074000000ffff0affffff000000ff");
    Info ii = callInfo(2); ii.phone = 1; ii.signal = 2;
    check("incoming info", info(0x0a, ii), "0a09010002000000000000040202");
    // the track skip list (Bluetooth audio, trace 5, list 0e): the title cut at 25 characters as the HMI does
    r.clear();
    r.push_back(symbolRow(1, 2));
    r.push_back(textRow("Walk With It (La La La) (Remix)", true));
    r.push_back(symbolRow(2, 1));
    check("skip list", content(0x0e, r),
          "00000000010e0300020000000100020e0200010000570061006c006b0020005700690074006800200049007400200028004c00610020004c00610020004c006100290020002800000000030e03000100000002ffff0effffff000000ff");
    check("skip list info", info(0x0e, skipListInfo()), "0e03000000000000000000040403");
    // the station list (trace 5, list 0a), its first row, and its info
    r.clear();
    r.push_back(stationRow("100.6"));
    std::vector<uint8_t> s = content(0x0a, r);
    s.resize(3 + 7 + 10 + 2 + 1);
    check("station row", s, "00000000010a01000100003100300030002e0036000000");
    check("station info", info(0x0a, stationListInfo()), "0a01000000000000000000030103");
    // the test list the cluster showed (car 2026-12-03) and its closing
    r.clear();
    r.push_back(textRow("CarPlay test 1", true));
    r.push_back(textRow("CarPlay test 2", true));
    check("test list", content(0x80, r),
          "000000000180020001000043006100720050006c006100790020007400650073007400200031000000000280020001000043006100720050006c006100790020007400650073007400200032000000ffff80ffffff000000ff");
    check("closed content", content(0x81, std::vector<Row>()), "000000ffff81ffffff000000ff");
    check("closed position", position(0x81, 0, 0, 0), "81000000000000");
    check("closed info", info(0x81, closedInfo(2)), "8100000002000000000000000000");
    // broken UTF-8 and characters outside the BMP become '?'
    r.clear();
    r.push_back(textRow("a\xff" "b\xf0\x9f\x98\x80" "c", true));
    s = content(0x01, r);
    check("broken text", std::vector<uint8_t>(s.begin() + 10, s.begin() + 20), "0061003f0062003f0063");
    printf("%d of %d checks passed\n", g_n - g_fail, g_n);
    return g_fail ? 1 : 0;
}
