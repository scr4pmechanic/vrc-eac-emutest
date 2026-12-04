#pragma once

#define GAME_HANDLE_NAME "vrchat.exe"

// Relative to the executable, not the working directory: LoadLibraryA resolves a bare
// relative path against the CWD, which under Proton and Steam is frequently somewhere
// else entirely. bootstrapper::main joins this onto utils::executable_directory().
#define EOS_SDK_RELATIVE_PATH R"(VRChat_Data\Plugins\x86_64\EOSSDK-Win64-Shipping.dll)"