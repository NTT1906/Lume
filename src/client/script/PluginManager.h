#pragma once
#include "ScriptingObject.h"
#include "client/manager/Manager.h"
#include "client/event/Listener.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <expected>
#include <functional>
#include <mutex>
#include <optional>
#include <queue>
#include <thread>
#include <unordered_set>
#include <variant>

class PluginManager final : public Listener {
public:
    PluginManager();
    ~PluginManager();

    static std::filesystem::path getPluginsDir();
    static std::filesystem::path getPrerunPluginsDir();

    std::shared_ptr<class JsPlugin> loadPlugin(std::wstring const& folderPath, bool run = true);
    std::shared_ptr<class JsPlugin> getPluginByName(std::wstring const& name);
    std::shared_ptr<class JsPlugin> getPluginById(std::string const& id);

    [[nodiscard]] static bool isPluginInstalled(std::string const& id);

    void forEach(std::function<void(std::shared_ptr<JsPlugin>)> callback) {
        for (auto& plugin : items | std::views::values) {
            callback(plugin);
        }
    }

    void popScript(std::shared_ptr<JsPlugin> ptr);
    void reportError(JsValueRef except, std::wstring filePath);
    void handleErrors(JsErrorCode code);
    bool loadPrerunScripts();
    void runScriptingOperations();

    struct PluginInfo {
        std::string id;
        std::wstring name, author, version, desc;
        std::vector<std::string> files;
    };

    // Market metadata is fetched on a background thread. The render/UI thread only reads the
    // cached snapshot and its generation counter; it never performs network I/O.
    void ensureMarketPluginsLoading();
    [[nodiscard]] std::vector<PluginInfo> getMarketPlugins();
    [[nodiscard]] uint64_t getMarketGeneration() const noexcept {
        return marketGeneration.load(std::memory_order_acquire);
    }
    std::vector<PluginInfo> fetchPlugins();

    // Plugin installs run on a background worker. The completion callback is invoked on the
    // client thread during runScriptingOperations(), never on the worker thread.
    bool startInstallScript(std::string const& name,
                            std::function<void(std::expected<void, std::string>)> onComplete = {});
    [[nodiscard]] bool isInstallInProgress(std::string const& id);
    [[nodiscard]] uint64_t getInstallGeneration() const noexcept {
        return installGeneration.load(std::memory_order_acquire);
    }

    void init();
    void initListeners();
    void unloadScript(std::shared_ptr<JsPlugin> ptr);
    void unloadAll();

    enum class Permission {
        SendChat,
        Operator,
    };

    bool hasPermission(JsPlugin* script, Permission perm);
    static bool scriptingSupported();

    enum class EventType : size_t {
        WorldTick = 0,
        JoinGame,
        LeaveGame,
        ReceiveChat,
        Title,
        SendChat,
        Render2D,
        RenderDX,
        Attack,
        KeyPress,
        Click,
        Render3D,
        AppSuspended,
        LoadScript,
        UnloadScript,
        TextInput,
        Transfer,
        ChangeDimension,
        PreMove,
        PostMove,
        SetScore,
        ModalFormRequest,
        Count
    };

    static constexpr std::array<std::wstring_view, static_cast<size_t>(EventType::Count)> eventNames = {
        L"world-tick",        L"join-game",       L"leave-game",  L"receive-chat",
        L"title",             L"send-chat",       L"render2d",    L"renderDX",
        L"attack",            L"key-press",       L"click",       L"render3d",
        L"app-suspended",     L"load-script",     L"unload-script", L"text-input",
        L"transfer",          L"change-dimension", L"pre-move",    L"post-move",
        L"set-score",         L"modal-form-request",
    };

    struct Event {
        EventType type;
        struct Value {
            enum ValueType {
                Number = 1,
                String,
                EntityRef,
                Bool
            };

            std::wstring name;
            std::variant<std::nullptr_t, double, std::wstring, int64_t, bool> val = nullptr;

            explicit Value(std::wstring const& name)
                : name(name) {}

            Value() {}

            ~Value() {}
        };
        std::vector<Value> values = {};
        bool cancel;
        bool isCancellable;

        Event(EventType type, const std::vector<Value>& values, bool cancellable)
            : type(type)
            , values(values)
            , cancel(false)
            , isCancellable(cancellable) {}
    };

    [[nodiscard]] bool hasListeners(EventType type) const noexcept {
        return !eventListeners[static_cast<size_t>(type)].empty();
    }

    [[nodiscard]] static std::optional<EventType> findEventType(std::wstring_view name) noexcept {
        for (size_t i = 0; i < eventNames.size(); ++i) {
            if (eventNames[i] == name) return static_cast<EventType>(i);
        }
        return std::nullopt;
    }

    bool dispatchEvent(Event& ev);
    void uninitialize();
    std::array<std::vector<std::tuple<int, JsValueRef, JsContextRef>>, static_cast<size_t>(EventType::Count)>
        eventListeners = {};

private:
    struct InstallRequest {
        std::string name;
        std::string key;
        std::function<void(std::expected<void, std::string>)> onComplete;
    };
    struct InstallCompletion {
        std::expected<void, std::string> result;
        std::function<void(std::expected<void, std::string>)> onComplete;
    };

    JsPropertyIdRef getCachedPropertyId(JsContextRef ctx, std::wstring const& name);
    std::optional<std::vector<PluginInfo>> fetchMarketPluginsFromNetwork(std::atomic<bool> const& cancel);
    void marketFetchWorker();
    std::expected<void, std::string> installScriptOnWorker(std::string const& name,
                                                           std::atomic<bool> const& cancel);
    void installWorker();
    void drainInstallCompletions();
    bool ensureInstallWorkerStartedLocked();

    std::unordered_map<JsContextRef, std::unordered_map<std::wstring, JsPropertyIdRef>> propertyIdCache;
    std::map<std::string, std::shared_ptr<JsPlugin>> items;

    std::mutex marketMutex;
    std::vector<PluginInfo> marketPlugins;
    std::atomic<uint64_t> marketGeneration { 0 };
    std::atomic<bool> marketStopRequested { false };
    std::atomic<bool> marketFetchActive { false };
    bool marketFetchSucceeded = false;
    bool marketFetchFailed = false;
    std::chrono::steady_clock::time_point marketRetryAfter {};
    std::thread marketThread;

    std::mutex installMutex;
    std::condition_variable installCv;
    std::queue<InstallRequest> installQueue;
    std::vector<InstallCompletion> installCompletions;
    std::unordered_set<std::string> installingKeys;
    std::atomic<uint64_t> installGeneration { 0 };
    std::atomic<bool> installStopRequested { false };
    bool installWorkerStarted = false;
    std::thread installThread;
};
