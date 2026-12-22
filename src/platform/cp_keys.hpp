// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Required Notice: Copyright (c) 2026 nanaisu - NBT-AAD (https://github.com/Sq00ky/Supra-iDrive6-Android-Auto)
#ifndef CP_KEYS_HPP
#define CP_KEYS_HPP

namespace nbt {

// Android key codes / Android Auto extended key codes (all declared on input channel 7 in the SDR).
enum {
    CPK_HOME = 3, CPK_BACK = 4, CPK_CALL = 5,
    CPK_DPAD_UP = 19, CPK_DPAD_DOWN = 20, CPK_DPAD_LEFT = 21, CPK_DPAD_RIGHT = 22, CPK_DPAD_CENTER = 23,
    CPK_SEARCH = 84,
    CPK_ROTARY_CONTROLLER = 65536, CPK_MEDIA = 65537, CPK_NAVIGATION = 65538, CPK_TEL = 65540
};

} // namespace nbt

#endif
