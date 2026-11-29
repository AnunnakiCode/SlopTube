
// src/core/innertube/HistorySync.cpp
#include "Api.hpp"
#include <string>
#include <curl/curl.h>

void HistorySync::sync(const std::string& videoId, int durationMs) {
    if (videoId.empty()) return;

    // Construir el JSON que YouTube espera
    std::string json = "{";
    json += "\"context\":{\"client\":{\"clientName\":\"WEB\",\"clientVersion\":\"2.20240518.00.00\"}},";
    json += "\"videoId\":\"" + videoId + "\",";
    json += "\"timeOffsetMs\":" + std::to_string(durationMs) + ",";
    json += "\"status\":\"PLAYED\"";
    json += "}";

    // URL del endpoint
    std::string url = "https://www.youtube.com/youtubei/v1/update_history?key=AIzaSyAO_FJ2SlqU8Q47HLdKEXvYR3z6y9w_1Xg";

    // Inicializar CURL
    CURL* curl = curl_easy_init();
    if (curl) {
        struct curl_slist* headers = nullptr;
        headers = curl_slist_append(headers, "Content-Type: application/json");
        
        // Obtener las cookies de sesión actuales
        // Asumiendo que Api tiene una función getAuthCookies() o similar
        // Si no tienes esa función aún, tendrás que adaptarla a cómo guardas las cookies en tu proyecto
        std::string cookies = Api::getAuthCookies(); 
        headers = curl_slist_append(headers, ("Cookie: " + cookies).c_str());

        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        
        curl_easy_perform(curl);
        
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
    }
}
