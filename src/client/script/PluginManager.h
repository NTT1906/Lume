#pragma once
#include "ScriptingObject.h"
#include "client/manager/Manager.h"
#include "client/event/Listener.h"
#include <queue>
#include <variant>

class PluginManager final : public Listener {
public:
    PluginManager();

    static std::filesystem::path getPluginsDir();
    static std::filesystem::path getPrerunPluginsDir();

    static std::expected<void, std::string> installScript(std::string const& name);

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
    };
    std::vector<PluginInfo> fetchPluginsFromMarket();
    std::vector<PluginInfo> fetchPlugins();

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
    JsPropertyIdRef getCachedPropertyId(JsContextRef ctx, std::wstring const& name);
    std::unordered_map<JsContextRef, std::unordered_map<std::wstring, JsPropertyIdRef>> propertyIdCache;
    std::map<std::string, std::shared_ptr<JsPlugin>> items;
};
