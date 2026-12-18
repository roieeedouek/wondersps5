// Load the desktop's libcurl only when online play is requested. Offline play
// remains available without it, and HTTPS uses the system certificate store.
struct CurlApi {
    void *library = dlopen("libcurl.so.4", RTLD_NOW | RTLD_LOCAL);
    template<class T> T symbol(const char *name) {
        auto fn = library ? reinterpret_cast<T>(dlsym(library, name)) : nullptr;
        if (!fn) throw std::runtime_error("Online play needs libcurl.so.4");
        return fn;
    }
#define CURL_FN(name) decltype(&name) name##_fn = symbol<decltype(&name)>(#name)
    CURL_FN(curl_global_init);
    CURL_FN(curl_easy_init);
    CURL_FN(curl_easy_cleanup);
    CURL_FN(curl_easy_setopt);
    CURL_FN(curl_easy_perform);
    CURL_FN(curl_easy_getinfo);
    CURL_FN(curl_slist_append);
    CURL_FN(curl_slist_free_all);
#undef CURL_FN
    CurlApi() {
        if (curl_global_init_fn(CURL_GLOBAL_DEFAULT) != CURLE_OK)
            throw std::runtime_error("Cannot initialize libcurl");
    }
};

size_t receiveBody(char *data, size_t size, size_t count, void *user) noexcept {
    auto &body = *static_cast<std::string *>(user);
    if (!size || count > (262144 - body.size()) / size) return 0;
    try { body.append(data, size * count); } catch (...) { return 0; }
    return size * count;
}

std::string linuxRequest(const std::string &url, const std::string &method, const std::string &token,
                         const std::string &testAccess, const json *data, DWORD &status) {
    static CurlApi api;
    std::string body, encoded = data ? data->dump() : "";
    std::unique_ptr<curl_slist, decltype(api.curl_slist_free_all_fn)> headers(nullptr, api.curl_slist_free_all_fn);
    auto add = [&](const std::string &value) {
        if (value.find_first_of("\r\n\0", 0, 3) != std::string::npos) throw std::runtime_error("Invalid header");
        auto list = api.curl_slist_append_fn(headers.get(), value.c_str());
        if (!list) throw std::bad_alloc();
        headers.release();
        headers.reset(list);
    };
    add("Content-Type: application/json");
    if (!token.empty()) add("Authorization: Bearer " + token);
    if (!testAccess.empty()) add("X-Wonder-Test: " + testAccess);
    std::unique_ptr<CURL, decltype(api.curl_easy_cleanup_fn)> req(api.curl_easy_init_fn(), api.curl_easy_cleanup_fn);
    if (!req) throw std::runtime_error("HTTP initialization failed");
    auto set = [&](CURLoption opt, auto value) {
        if (api.curl_easy_setopt_fn(req.get(), opt, value) != CURLE_OK) throw std::runtime_error("HTTP option failed");
    };
    set(CURLOPT_URL, url.c_str());
    set(CURLOPT_USERAGENT, "Wondershot/3");
    set(CURLOPT_NOSIGNAL, 1L);
    set(CURLOPT_TIMEOUT_MS, 6000L);
    set(CURLOPT_CONNECTTIMEOUT_MS, 3000L);
    set(CURLOPT_FOLLOWLOCATION, 0L);
    set(CURLOPT_HTTPHEADER, headers.get());
    set(CURLOPT_WRITEFUNCTION, receiveBody);
    set(CURLOPT_WRITEDATA, &body);
    if (data) set(CURLOPT_POSTFIELDS, encoded.c_str());
    set(CURLOPT_CUSTOMREQUEST, method.c_str());
    long code = 0;
    if (api.curl_easy_perform_fn(req.get()) != CURLE_OK ||
        api.curl_easy_getinfo_fn(req.get(), CURLINFO_RESPONSE_CODE, &code) != CURLE_OK)
        throw std::runtime_error("Service request failed");
    status = static_cast<DWORD>(code);
    return body;
}
