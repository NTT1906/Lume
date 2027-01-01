#include "pch.h"
// brace yourselves
#include "PluginManager.h"
#include "client/Latite.h"
#include "client/misc/ClientMessageQueue.h"
#include "client/event/Eventing.h"
#include "client/event/events/UpdateEvent.h"

#include "mc/common/client/game/ClientInstance.h"
#include "mc/common/client/player/LocalPlayer.h"

#include "util/Logger.h"
#include <memory>

#include <expected>
#include "util/HttpClient.h"

#include "JsPlugin.h"

#include <algorithm>
#include <cctype>

namespace {
    std::atomic<uint64_t> gInstallTempCounter { 0 };

    std::string toLowerAscii(std::string value) {
        std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
            return static_cast<char>(std::tolower(ch));
        });
        return value;
    }

    bool isSafePluginFolderName(std::string const& name) {
        if (name.empty() || name == "." || name == "..") return false;
        for (unsigned char ch : name) {
            if (ch < 0x20 || ch == '\\' || ch == '/' || ch == ':' || ch == '*' || ch == '?' || ch == '"' ||
                ch == '<' || ch == '>' || ch == '|') {
                return false;
            }
        }
        return true;
    }

    bool isSafePluginRelativePath(std::string const& raw) {
        if (raw.empty() || raw.find(':') != std::string::npos) return false;
        const auto path = std::filesystem::path(util::StrToWStr(raw));
        if (path.empty() || path.is_absolute() || path.has_root_name() || path.has_root_directory()) return false;
        for (auto const& part : path) {
            if (part == L"." || part == L"..") return false;
        }
        return true;
    }

    std::vector<std::string> extractPluginFiles(nlohmann::json const& plug) {
        std::vector<std::string> files;
        if (!plug.is_object() || !plug.contains("files") || !plug["files"].is_array()) return files;
        for (auto const& file : plug["files"]) {
            if (file.is_string()) {
                files.push_back(file.get<std::string>());
            }
        }
        return files;
    }

    std::wstring uniqueInstallTempName(wchar_t const* prefix, std::wstring const& folderName) {
        const auto counter = gInstallTempCounter.fetch_add(1, std::memory_order_relaxed);
        return std::wstring(prefix) + folderName + L"-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
               std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(counter);
    }
}

PluginManager::PluginManager() {
}

PluginManager::~PluginManager() {
    marketStopRequested.store(true, std::memory_order_release);
    installStopRequested.store(true, std::memory_order_release);

    std::thread marketWorker;
    {
        std::lock_guard<std::mutex> lock(marketMutex);
        marketWorker = std::move(marketThread);
    }

    std::thread installWorkerThread;
    {
        std::lock_guard<std::mutex> lock(installMutex);
        while (!installQueue.empty()) {
            installingKeys.erase(installQueue.front().key);
            installQueue.pop();
        }
        installCompletions.clear();
        installWorkerThread = std::move(installThread);
    }
    installCv.notify_all();

    if (installWorkerThread.joinable()) {
        installWorkerThread.join();
    }
    if (marketWorker.joinable()) {
        marketWorker.join();
    }
}

std::filesystem::path PluginManager::getPluginsDir() {
    return util::GetLatitePath() / "Plugins";
}

std::filesystem::path PluginManager::getPrerunPluginsDir() {
    return getPluginsDir();
}

std::shared_ptr<JsPlugin> PluginManager::loadPlugin(std::wstring const& folderPath, bool run) {
    auto& fPathW = folderPath;
    auto scriptPath = getPluginsDir() / fPathW;
    if (!std::filesystem::exists(scriptPath)) return nullptr;

    for (auto& scr : this->items | std::views::values) {
        if (std::filesystem::absolute(scr->getPath()) == std::filesystem::absolute(scriptPath)) {
            Latite::getClientMessageQueue().push(
                util::Format(std::format("Plugin {} is already loaded.", util::WStrToStr(scr->getName()))));
            return nullptr;
        }
    }

    auto myScript = std::make_shared<JsPlugin>(scriptPath);
    if (!myScript->load()) return nullptr;
    this->items.insert({ util::WStrToStr(myScript->getFolderName()), myScript });

    if (run && hasListeners(EventType::LoadScript)) {
        Event::Value val { L"scriptName" };
        val.val = myScript->getName();
        Event::Value val2 { L"scriptVersion" };
        val2.val = myScript->getVersion();
        Event::Value val3 { L"scriptAuthor" };
        val3.val = myScript->getAuthor();
        Event newEv { EventType::LoadScript, { val, val2, val3 }, false };
        dispatchEvent(newEv);
    }
    return myScript;
}

std::shared_ptr<JsPlugin> PluginManager::getPluginByName(std::wstring const& name) {
    for (auto& script : items | std::views::values) {
        if (script->getName() == name) {
            return script;
        }
    }
    return nullptr;
}

bool PluginManager::isPluginInstalled(std::string const& id) {
    for (auto& dirEntry : std::filesystem::directory_iterator(getPluginsDir())) {
        if (dirEntry.is_directory()) {
            if (dirEntry.path().stem().string() == id) {
                return true;
            }
        }
    }
    return false;
}

std::shared_ptr<class JsPlugin> PluginManager::getPluginById(std::string const& id) {
    auto it = items.find(id);

    if (it == items.end()) return nullptr;

    return it->second;
}

void PluginManager::popScript(std::shared_ptr<JsPlugin> ptr) {
    for (auto it = items.begin(); it != items.end(); ++it) {
        if (it->second == ptr) {
            unloadScript(it->second);
            items.erase(it);
            return;
        }
    }
}

void PluginManager::reportError(JsValueRef except, std::wstring filePath) {
    auto str = util::WStrToStr(Chakra::ToString(except));
    auto stack = Chakra::GetStringProperty(except, L"stack");

    std::stringstream ss;
    ss << "&c" << util::WStrToStr(stack);

    Latite::getClientMessageQueue().display(util::Format(ss.str()));
    Logger::Info("(plugin/{}) ({}) {}", util::WStrToStr(JsScript::getThis()->getPlugin()->getName()),
                 JsScript::getThis()->getRelativePath().string(), util::WStrToStr(stack));

    // not sure if you release the exception or not, will do it anyway
    Chakra::Release(except);
}

void PluginManager::handleErrors(JsErrorCode code) {
    JsContextRef ctx;
    JS::JsGetCurrentContext(&ctx);
    JsScript* script = JsScript::getThis();
    if (script) {
        if (code == JsErrorScriptException) {
            JsValueRef except;
            JS::JsGetAndClearException(&except);
            reportError(except, script->data.name);
        } else if (code != JsNoError) {
            Latite::getClientMessageQueue().display(
                util::Format(std::format("&cA JS error occurred in script {}: JsErrorCode 0x{:X}",
                                         util::WStrToStr(script->data.name), (int)code)));
            Logger::Info("(plugin/{}) ({}) Js ErrorCode: 0x{:X}", util::WStrToStr(script->getPlugin()->getName()),
                         script->getRelativePath().string(), (int)code);
        }
    }
}

bool PluginManager::loadPrerunScripts() {
    if (!scriptingSupported()) {
        Logger::Warn("Scripting is not supported. Please try restarting your game.");
        return false;
    }

    auto prerunPath = getPrerunPluginsDir();
    std::filesystem::create_directory(prerunPath);
    for (auto& dirEntry : std::filesystem::directory_iterator(prerunPath)) {
        if (dirEntry.is_directory()) {
            auto pluginJsonPath = dirEntry.path() / JsPlugin::PLUGIN_MANIFEST_FILE;
            std::ifstream ifs { pluginJsonPath };

            bool res = loadPlugin(dirEntry.path().filename().wstring(), true) == nullptr;

            if (!ifs.fail()) {
                try {
                    auto json = json::parse(ifs);
                    json["lastLaunch"] = res;
                    ifs.close();

                    std::ofstream ofs { pluginJsonPath };
                    if (!ofs.fail()) {
                        ofs << std::setw(4) << json;
                    }
                } catch (nlohmann::json::parse_error&) {}
            }
        }
    }
    return true;
}

void PluginManager::runScriptingOperations() {
    drainInstallCompletions();
    if (!scriptingSupported()) return;

    for (auto& plug : this->items | std::views::values) {
        plug->handleAsyncOperations();

        for (auto& scr : plug->getScripts()) {
            auto callTimer = [this](std::shared_ptr<JsScript::JsTimeout> const& timer) {
                Chakra::SetContext(timer->context);
                JsValueRef res = JS_INVALID_REFERENCE;
                const JsErrorCode code = Chakra::CallFunction(timer->callback, &timer->callback, 1, &res);
                handleErrors(code);
                if (res != JS_INVALID_REFERENCE) {
                    JS::JsRelease(res, nullptr);
                }
            };

            // timeouts: snapshot due IDs, then re-find each timer before firing so callbacks can
            // safely add/remove timers without invalidating an iterator held across the call.
            {
                std::vector<int> dueTimeoutIds;
                const auto now = std::chrono::system_clock::now();
                for (auto const& timer : scr->timeouts) {
                    if (!timer) continue;
                    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(now - timer->createTime);
                    if (duration.count() > timer->time) {
                        dueTimeoutIds.push_back(timer->id);
                    }
                }

                for (int id : dueTimeoutIds) {
                    auto it = std::find_if(scr->timeouts.begin(), scr->timeouts.end(),
                                           [id](std::shared_ptr<JsScript::JsTimeout> const& timer) {
                                               return timer && timer->id == id;
                                           });
                    if (it == scr->timeouts.end()) continue;
                    auto timer = *it;
                    scr->timeouts.erase(it);
                    callTimer(timer);
                }
            }

            // intervals
            {
                std::vector<int> dueIntervalIds;
                const auto now = std::chrono::system_clock::now();
                for (auto const& timer : scr->intervals) {
                    if (!timer) continue;
                    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(now - timer->createTime);
                    if (duration.count() > timer->time) {
                        dueIntervalIds.push_back(timer->id);
                    }
                }

                for (int id : dueIntervalIds) {
                    auto it = std::find_if(scr->intervals.begin(), scr->intervals.end(),
                                           [id](std::shared_ptr<JsScript::JsTimeout> const& timer) {
                                               return timer && timer->id == id;
                                           });
                    if (it == scr->intervals.end()) continue;
                    auto timer = *it;
                    timer->createTime = std::chrono::system_clock::now();
                    callTimer(timer);
                }
            }
        }
    }

    // drawing
    if (hasListeners(EventType::RenderDX)) {
        Event ev { EventType::RenderDX, {}, false };
        dispatchEvent(ev);
    }
}

bool PluginManager::isInstallInProgress(std::string const& id) {
    const std::string key = toLowerAscii(id);
    std::lock_guard<std::mutex> lock(installMutex);
    return installingKeys.contains(key);
}

bool PluginManager::ensureInstallWorkerStartedLocked() {
    if (installWorkerStarted) return true;
    if (installStopRequested.load(std::memory_order_acquire)) return false;
    try {
        installThread = std::thread([this]() { installWorker(); });
        installWorkerStarted = true;
        return true;
    } catch (std::exception const& e) {
        Logger::Warn("Could not start plugin install worker: {}", e.what());
    } catch (...) {
        Logger::Warn("Could not start plugin install worker: unknown exception");
    }
    return false;
}

bool PluginManager::startInstallScript(std::string const& name,
                                       std::function<void(std::expected<void, std::string>)> onComplete) {
    if (name.empty()) return false;
    const std::string key = toLowerAscii(name);

    {
        std::lock_guard<std::mutex> lock(installMutex);
        if (installStopRequested.load(std::memory_order_acquire) || installingKeys.contains(key)) {
            return false;
        }
        if (!installWorkerStarted && !ensureInstallWorkerStartedLocked()) {
            return false;
        }
        installingKeys.insert(key);
        installQueue.push(InstallRequest { name, key, std::move(onComplete) });
    }
    installCv.notify_one();
    return true;
}

void PluginManager::drainInstallCompletions() {
    std::vector<InstallCompletion> completions;
    {
        std::lock_guard<std::mutex> lock(installMutex);
        if (installCompletions.empty()) return;
        completions.swap(installCompletions);
    }

    for (auto& completion : completions) {
        if (!completion.onComplete) continue;
        try {
            completion.onComplete(std::move(completion.result));
        } catch (std::exception const& e) {
            Logger::Warn("Plugin install completion callback failed: {}", e.what());
        } catch (...) {
            Logger::Warn("Plugin install completion callback failed: unknown exception");
        }
    }
}

std::expected<void, std::string> PluginManager::installScriptOnWorker(std::string const& inName,
                                                                      std::atomic<bool> const& cancel) {
    auto cancelled = [&cancel]() noexcept {
        return cancel.load(std::memory_order_acquire);
    };
    if (cancelled()) {
        return std::unexpected("Cancelled");
    }

    const std::wstring registry = L"https://raw.githubusercontent.com/LatiteScripting/Scripts/master/Plugins";
    http::RequestOptions options;
    options.resolveTimeoutMs = 2000;
    options.connectTimeoutMs = 2000;
    options.sendTimeoutMs = 2000;
    options.receiveTimeoutMs = 3000;
    options.cancelFlag = &cancel;

    const std::string lookup = toLowerAscii(inName);
    std::string folderName;
    std::vector<std::string> files;
    bool haveSpec = false;

    // Prefer the cached market metadata to avoid re-downloading plugins.json.
    for (auto const& info : getMarketPlugins()) {
        if (toLowerAscii(info.id) == lookup && !info.files.empty()) {
            folderName = info.id;
            files = info.files;
            haveSpec = true;
            break;
        }
    }

    if (!haveSpec) {
        auto index = http::request(L"GET", registry + L"/plugins.json", {}, {}, options);
        if (!index) {
            return std::unexpected(cancelled() ? std::string("Cancelled") : index.error());
        }
        if (index->status != 200) {
            return std::unexpected("Could not fetch the plugin list (HTTP " + std::to_string(index->status) + ")");
        }

        nlohmann::json scriptsJson;
        try {
            scriptsJson = nlohmann::json::parse(index->body);
        } catch (nlohmann::json::exception const& error) {
            return std::unexpected("JSON parse error while installing plugin: " + std::string(error.what()));
        }

        if (!scriptsJson.is_object() || !scriptsJson.contains("plugins") || !scriptsJson["plugins"].is_array()) {
            return std::unexpected("The plugin index is invalid");
        }

        for (auto const& js : scriptsJson["plugins"]) {
            if (cancelled()) {
                return std::unexpected("Cancelled");
            }
            if (!js.is_object() || !js.contains("name") || !js["name"].is_string() || !js.contains("files") ||
                !js["files"].is_array()) {
                continue;
            }
            std::string name = js["name"].get<std::string>();
            if (toLowerAscii(name) != lookup) continue;
            folderName = name;
            files = extractPluginFiles(js);
            haveSpec = true;
            break;
        }
        if (!haveSpec) {
            return std::unexpected("Could not find script " + inName);
        }
    }

    if (!isSafePluginFolderName(folderName)) {
        return std::unexpected("Invalid plugin folder name");
    }
    if (files.empty()) {
        return std::unexpected("Plugin file list is empty");
    }

    const auto pluginsDir = getPrerunPluginsDir();
    const std::wstring folderNameW = util::StrToWStr(folderName);
    const auto targetPath = pluginsDir / folderNameW;
    const auto stagingPath = pluginsDir / uniqueInstallTempName(L".lume-install-", folderNameW);

    struct StagingGuard {
        std::filesystem::path path;
        bool cleanup = true;
        ~StagingGuard() {
            if (cleanup && !path.empty()) {
                std::error_code ec;
                std::filesystem::remove_all(path, ec);
            }
        }
    } stagingGuard { stagingPath };

    std::error_code ec;
    std::filesystem::create_directories(pluginsDir, ec);
    if (ec) {
        return std::unexpected("Could not create plugin directory: " + ec.message());
    }
    std::filesystem::create_directories(stagingPath, ec);
    if (ec) {
        return std::unexpected("Could not create temporary plugin directory: " + ec.message());
    }

    for (auto const& file : files) {
        if (cancelled()) {
            return std::unexpected("Cancelled");
        }
        if (!isSafePluginRelativePath(file)) {
            return std::unexpected("Invalid plugin file path");
        }

        const auto fileW = util::StrToWStr(file);
        auto download = http::request(L"GET", registry + L"/" + folderNameW + L"/" + fileW, {}, {}, options);
        if (!download) {
            return std::unexpected(cancelled() ? std::string("Cancelled") : download.error());
        }
        if (download->status != 200) {
            return std::unexpected("Could not download plugin file (HTTP " + std::to_string(download->status) + ")");
        }
        if (cancelled()) {
            return std::unexpected("Cancelled");
        }

        const auto downloadPath = stagingPath / std::filesystem::path(fileW);
        std::filesystem::create_directories(downloadPath.parent_path(), ec);
        if (ec) {
            return std::unexpected("Could not create plugin directory: " + ec.message());
        }

        std::ofstream ofs(downloadPath, std::ios::binary | std::ios::trunc);
        if (ofs.fail()) {
            return std::unexpected("Error opening file: " + std::to_string(*_errno()));
        }
        ofs.write(reinterpret_cast<char const*>(download->body.data()), download->body.size());
        if (!ofs) {
            return std::unexpected("Error writing plugin file");
        }
        ofs.close();
    }

    if (cancelled()) {
        return std::unexpected("Cancelled");
    }

    const auto backupPath = pluginsDir / uniqueInstallTempName(L".lume-backup-", folderNameW);
    const bool targetExists = std::filesystem::exists(targetPath, ec) && !ec;
    if (ec) {
        return std::unexpected("Could not inspect existing plugin folder: " + ec.message());
    }
    if (targetExists) {
        std::filesystem::rename(targetPath, backupPath, ec);
        if (ec) {
            return std::unexpected("Could not replace existing plugin folder: " + ec.message());
        }
    }

    std::filesystem::rename(stagingPath, targetPath, ec);
    if (ec) {
        if (targetExists) {
            std::error_code restoreEc;
            std::filesystem::rename(backupPath, targetPath, restoreEc);
        }
        return std::unexpected("Could not install plugin files: " + ec.message());
    }
    stagingGuard.cleanup = false;

    if (targetExists) {
        std::error_code removeEc;
        std::filesystem::remove_all(backupPath, removeEc);
    }
    return {};
}

void PluginManager::installWorker() {
    for (;;) {
        InstallRequest request;
        {
            std::unique_lock<std::mutex> lock(installMutex);
            installCv.wait(lock, [this]() {
                return installStopRequested.load(std::memory_order_acquire) || !installQueue.empty();
            });
            if (installStopRequested.load(std::memory_order_acquire)) {
                break;
            }
            request = std::move(installQueue.front());
            installQueue.pop();
        }

        std::expected<void, std::string> result;
        try {
            result = installScriptOnWorker(request.name, installStopRequested);
        } catch (std::exception const& e) {
            result = std::unexpected("Plugin install failed: " + std::string(e.what()));
        } catch (...) {
            result = std::unexpected("Plugin install failed: unknown exception");
        }

        const bool cancelled = installStopRequested.load(std::memory_order_acquire);
        {
            std::lock_guard<std::mutex> lock(installMutex);
            installingKeys.erase(request.key);
            if (!cancelled) {
                if (result.has_value()) {
                    installGeneration.fetch_add(1, std::memory_order_acq_rel);
                }
                installCompletions.push_back(
                    InstallCompletion { std::move(result), std::move(request.onComplete) });
            }
        }
    }

    std::lock_guard<std::mutex> lock(installMutex);
    while (!installQueue.empty()) {
        installingKeys.erase(installQueue.front().key);
        installQueue.pop();
    }
}

void PluginManager::ensureMarketPluginsLoading() {
    std::lock_guard<std::mutex> lock(marketMutex);
    if (marketFetchActive.load(std::memory_order_acquire) || marketFetchSucceeded) {
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (marketFetchFailed && now < marketRetryAfter) {
        return;
    }

    if (marketThread.joinable()) {
        marketThread.join();
    }

    marketStopRequested.store(false, std::memory_order_release);
    marketFetchFailed = false;
    marketFetchActive.store(true, std::memory_order_release);
    marketThread = std::thread([this]() { marketFetchWorker(); });
}

std::vector<PluginManager::PluginInfo> PluginManager::getMarketPlugins() {
    std::lock_guard<std::mutex> lock(marketMutex);
    return marketPlugins;
}

std::optional<std::vector<PluginManager::PluginInfo>> PluginManager::fetchMarketPluginsFromNetwork(
    std::atomic<bool> const& cancel) {
    using namespace std::chrono_literals;

    std::vector<PluginInfo> list;
    const std::wstring registry = L"https://raw.githubusercontent.com/LatiteScripting/Scripts/master/Plugins";

    http::RequestOptions options;
    options.resolveTimeoutMs = 2000;
    options.connectTimeoutMs = 2000;
    options.sendTimeoutMs = 2000;
    options.receiveTimeoutMs = 3000;
    options.cancelFlag = &cancel;

    auto cancelled = [&cancel]() noexcept {
        return cancel.load(std::memory_order_acquire);
    };
    const auto deadline = std::chrono::steady_clock::now() + 20s;

    if (cancelled()) {
        return std::nullopt;
    }

    auto index = http::request(L"GET", registry + L"/plugins.json", {}, {}, options);
    if (!index) {
        if (!cancelled()) {
            Logger::Warn("Market plugin fetch failed: {}", index.error());
        }
        return std::nullopt;
    }
    if (index->status != 200) {
        Logger::Warn("Market plugin fetch failed: HTTP {}", index->status);
        return std::nullopt;
    }

    nlohmann::json scriptsJson;
    try {
        scriptsJson = nlohmann::json::parse(index->body);
    } catch (nlohmann::json::exception const&) {
        Logger::Warn("The plugin index is invalid");
        return std::nullopt;
    }

    if (!scriptsJson.is_object() || !scriptsJson.contains("plugins") || !scriptsJson["plugins"].is_array()) {
        Logger::Warn("The plugin index is invalid");
        return std::nullopt;
    }

    auto& arr = scriptsJson["plugins"];

    for (auto& plug : arr) {
        if (cancelled()) {
            return std::nullopt;
        }
        if (std::chrono::steady_clock::now() > deadline) {
            Logger::Warn("Market plugin fetch timed out");
            break;
        }
        if (!plug.is_object() || !plug.contains("name") || !plug["name"].is_string()) continue;

        std::string id = plug["name"].get<std::string>();
        auto pluginFolder = registry + L"/" + util::StrToWStr(id);

        auto manifest = http::request(L"GET", pluginFolder + L"/plugin.json", {}, {}, options);
        if (!manifest) {
            if (cancelled()) {
                return std::nullopt;
            }
            Logger::Warn("Market plugin fetch failed for {}: {}", id, manifest.error());
            break;
        }
        if (manifest->status != 200) continue;

        json pluginJson;
        try {
            pluginJson = nlohmann::json::parse(manifest->body);
        } catch (nlohmann::json::exception const&) {
            continue;
        }

        if (!pluginJson.is_object()) continue;

        bool hasName = pluginJson.contains("name") && pluginJson["name"].is_string();
        bool hasAuthor = pluginJson.contains("author") && pluginJson["author"].is_string();
        bool hasVersion = pluginJson.contains("version") && pluginJson["version"].is_string();
        bool hasDescription = pluginJson.contains("description") && pluginJson["description"].is_string();

        if (hasName && hasAuthor && hasVersion && hasDescription) {
            list.emplace_back(PluginInfo { id, util::StrToWStr(pluginJson["name"].get<std::string>()),
                                           util::StrToWStr(pluginJson["author"].get<std::string>()),
                                           util::StrToWStr(pluginJson["version"].get<std::string>()),
                                           util::StrToWStr(pluginJson["description"].get<std::string>()),
                                           extractPluginFiles(plug) });
        } else {
            Logger::Info("Plugin '{}' has an invalid plugin.json", id);
        }
    }

    if (cancelled()) {
        return std::nullopt;
    }
    return list;
}

void PluginManager::marketFetchWorker() {
    struct FinishGuard {
        PluginManager* self;
        ~FinishGuard() {
            self->marketFetchActive.store(false, std::memory_order_release);
        }
    } finishGuard { this };

    std::optional<std::vector<PluginInfo>> fetched;
    try {
        fetched = fetchMarketPluginsFromNetwork(marketStopRequested);
    } catch (std::exception const& e) {
        Logger::Warn("Market plugin fetch failed: {}", e.what());
    } catch (...) {
        Logger::Warn("Market plugin fetch failed: unknown exception");
    }

    if (marketStopRequested.load(std::memory_order_acquire)) {
        return;
    }

    std::lock_guard<std::mutex> lock(marketMutex);
    if (fetched) {
        marketPlugins = std::move(*fetched);
        marketFetchSucceeded = true;
        marketFetchFailed = false;
        marketGeneration.fetch_add(1, std::memory_order_acq_rel);
    } else {
        marketFetchFailed = true;
        marketRetryAfter = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    }
}

std::vector<PluginManager::PluginInfo> PluginManager::fetchPlugins() {
    std::vector<PluginInfo> list = {};
    return list;
}

void PluginManager::init() {
    auto scriptsPath = getPluginsDir();
    std::filesystem::create_directory(scriptsPath);

    ensureMarketPluginsLoading();
    initListeners();
    int id = 0;
    // this->objects.push_back(std::make_shared<ClientScriptingObject>(id++));
    // this->objects.push_back(std::make_shared<GameScriptingObject>(id++));
    // this->objects.push_back(std::make_shared<GraphicsScriptingObject>(id++));
    // this->objects.push_back(std::make_shared<Graphics3DScriptingObject>(id++));
}

void PluginManager::initListeners() {
    for (auto& listeners : eventListeners) {
        listeners.clear();
    }
}

void PluginManager::unloadScript(std::shared_ptr<JsPlugin> ptr) {
    if (hasListeners(EventType::UnloadScript)) {
        Event::Value val { L"scriptName" };
        val.name = L"scriptName";
        val.val = ptr->getName();
        Event newEv { EventType::UnloadScript, { val }, false };
        dispatchEvent(newEv);
    }

    for (auto& listeners : this->eventListeners) {
        if (!listeners.empty()) {
            auto it = listeners.begin();
            while (it != listeners.end()) {
                auto& scr = ptr->getScripts();
                auto removeIt = std::remove_if(scr.begin(), scr.end(), [&](const auto& script) {
                    return !script || std::get<2>(*it) == script->getContext();
                });

                if (removeIt != scr.end()) {
                    JsContextRef ctx = std::get<2>(*it);
                    propertyIdCache.erase(ctx);
                    Chakra::SetContext(ctx);
                    unsigned int refCount;
                    JS::JsRelease(std::get<1>(*it), &refCount);
                    it = listeners.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }
}

void PluginManager::unloadAll() {
    std::vector<std::shared_ptr<JsPlugin>> scripts;
    for (auto& script : this->items | std::views::values) {
        scripts.push_back(script);
    }

    for (auto& script : scripts) {
        popScript(script);
    }
}

bool PluginManager::hasPermission(JsPlugin* script, Permission perm) {
    auto player = SDK::ClientInstance::get()->getLocalPlayer();
    if (!player) {
#if LATITE_DEBUG
        Logger::Warn("[Script] attempt to call hasPermission while player does not exist!");
#endif
        return false;
    }
    switch (perm) {
    case Permission::SendChat:
        return script->isTrusted() || player->getCommandPermissionLevel() > 0;
    case Permission::Operator:
        return player->getCommandPermissionLevel() > 0;
    }
    return false;
}

bool PluginManager::scriptingSupported() {
    return JS::JsAddRef;
}

void PluginManager::uninitialize() {
    for (auto& script : this->items | std::views::values) {
        popScript(script);
    }
    propertyIdCache.clear();
}

JsPropertyIdRef PluginManager::getCachedPropertyId(JsContextRef ctx, std::wstring const& name) {
    auto& ctxCache = propertyIdCache[ctx];
    if (auto it = ctxCache.find(name); it != ctxCache.end()) {
        return it->second;
    }
    JsPropertyIdRef idRef = JS_INVALID_REFERENCE;
    JS::JsGetPropertyIdFromName(name.c_str(), &idRef);
    ctxCache.emplace(name, idRef);
    return idRef;
}

bool PluginManager::dispatchEvent(Event& ev) {
    auto& listeners = eventListeners[static_cast<size_t>(ev.type)];
    if (listeners.empty()) return false;

    if (ev.isCancellable) {
        Event::Value val {};
        val.val = false;
        val.name = L"cancel";
        ev.values.push_back(val);
    }

    const bool hasEventObj = !ev.values.empty();
    std::vector<std::pair<JsContextRef, JsValueRef>> contextObjects;
    JsContextRef currentCtx = nullptr;

    auto releaseContextObjects = [&]() {
        for (auto& [objCtx, objRef] : contextObjects) {
            if (currentCtx != objCtx) {
                Chakra::SetContext(objCtx);
                currentCtx = objCtx;
            }
            Chakra::Release(objRef);
        }
        contextObjects.clear();
    };

    for (auto& l : listeners) {
        JsContextRef ctx = std::get<2>(l);
        if (currentCtx != ctx) {
            Chakra::SetContext(ctx);
            currentCtx = ctx;
        }

        JsValueRef params[2] = {};
        JS::JsGetUndefinedValue(&params[0]);

        if (hasEventObj) {
            JsValueRef eventObj = JS_INVALID_REFERENCE;
            for (auto& [cachedCtx, cachedObj] : contextObjects) {
                if (cachedCtx == ctx) {
                    eventObj = cachedObj;
                    break;
                }
            }

            if (eventObj == JS_INVALID_REFERENCE) {
                JS::JsCreateObject(&eventObj);
                JS::JsAddRef(eventObj, nullptr);

                for (auto& val : ev.values) {
                    JsValueRef ref = JS_INVALID_REFERENCE;
                    switch (val.val.index()) {
                    case Event::Value::Bool: {
                        JS::JsBoolToBoolean(std::get<bool>(val.val), &ref);
                    } break;
                    case Event::Value::Number: {
                        JS::JsDoubleToNumber(std::get<double>(val.val), &ref);
                    } break;
                    case Event::Value::String: {
                        JS::JsPointerToString(std::get<std::wstring>(val.val).c_str(),
                                              std::get<std::wstring>(val.val).size(), &ref);
                    } break;
                    case Event::Value::EntityRef:

                    {
                        // TODO: Entity refs
                    } break;
                    default:
                        releaseContextObjects();
                        throw std::runtime_error("unknown value");
                    }
                    JsPropertyIdRef idRef = getCachedPropertyId(ctx, val.name);
                    JS::JsSetProperty(eventObj, idRef, ref, true);
                    Chakra::Release(ref);
                }
                contextObjects.emplace_back(ctx, eventObj);
            }
            params[1] = eventObj;
        } else {
            params[1] = params[0];
        }

        JsValueRef ret = JS_INVALID_REFERENCE;

        // int refc1 = Chakra::GetRefCount(l.first);
        // int refc = Chakra::GetRefCount(params[1]);
        handleErrors(Chakra::CallFunction(std::get<1>(l), params, 2, &ret));

        bool cancelled = false;
        if (ev.isCancellable) {
            JsValueRef cancelVal = JS_INVALID_REFERENCE;
            JS::JsGetProperty(params[1], getCachedPropertyId(ctx, L"cancel"), &cancelVal);
            cancelled = Chakra::GetBool(cancelVal);
        }

        Chakra::Release(ret);
        // Chakra::Release(params[0]);

        if (cancelled) {
            releaseContextObjects();
            return true;
        }
    }
    releaseContextObjects();
    return false;
}
