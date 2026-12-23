#pragma once
// Speed limits say nothing in a build with a sanitizer: it is several times slower.
#if defined (__SANITIZE_ADDRESS__) || defined (__SANITIZE_THREAD__)
constexpr bool kSanitized = true;
#elif defined (__has_feature)
 #if __has_feature (address_sanitizer) || __has_feature (thread_sanitizer)
constexpr bool kSanitized = true;
 #else
constexpr bool kSanitized = false;
 #endif
#else
constexpr bool kSanitized = false;
#endif
