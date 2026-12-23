#pragma once
#include <curl/curl.h>

inline CURLcode initialize_home_curl()
{
    static const auto status = curl_global_init(CURL_GLOBAL_DEFAULT);
    return status;
}
