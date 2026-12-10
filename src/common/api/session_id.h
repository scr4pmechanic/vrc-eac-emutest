#pragma once

// Envelope ids, odd for requests and even for responses. constexpr rather than #define so
// they keep a type and stay usable as case labels.
inline constexpr unsigned char ID2STRING_REQ_ID = 1;
inline constexpr unsigned char ID2STRING_RES_ID = 2;
inline constexpr unsigned char LOGIN_REQ_ID = 3;
inline constexpr unsigned char LOGIN_RES_ID = 4;
inline constexpr unsigned char LOGIN_STATUS_REQ_ID = 5;
inline constexpr unsigned char LOGIN_STATUS_RES_ID = 6;