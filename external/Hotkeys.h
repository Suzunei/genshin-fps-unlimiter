#pragma once
#include <windows.h>
#include <cstdio>

// Actions are independent. A registration failure must never prevent capture.
struct DisplayHotkeys {
    struct Binding { UINT key; const char* label; };
    static constexpr Binding pauseKeys[]{{VK_F8, "Ctrl+Alt+F8"}, {VK_F9, "Ctrl+Alt+F9"}};
    static constexpr Binding rateKeys[]{{VK_F7, "Ctrl+Alt+F7"}, {VK_F6, "Ctrl+Alt+F6"}};
    static constexpr Binding exitKeys[]{{VK_END, "Ctrl+Alt+End"}, {VK_F10, "Ctrl+Alt+F10"}};
    static constexpr UINT modifiers = MOD_CONTROL | MOD_ALT | MOD_NOREPEAT;

    template<class Register>
    static const Binding* select(int id, Register attempt) {
        const auto& options = id == 1 ? pauseKeys : id == 2 ? exitKeys : rateKeys;
        for (const auto& key : options) {
            if (attempt(nullptr, id, modifiers, key.key)) return &key;
        }
        return nullptr;
    }

    const Binding* pause = select(1, RegisterHotKey);
    const Binding* exit = select(2, RegisterHotKey);

    const Binding* rate = nullptr;

    explicit DisplayHotkeys(bool generate = true) {
        if (generate) {
            rate = select(3, RegisterHotKey);
            if (rate) printf("切换 4x / 2x  %s%s\n", rate->label, rate == rateKeys ? "" : "  (备用)");
            else puts("倍率快捷键不可用。可用 -FrameMultiplier 2 或 4 指定启动倍率。");
        }
        if (pause) printf("暂停/恢复  %s%s\n", pause->label, pause == pauseKeys ? "" : "  (备用)");
        else puts("暂停快捷键不可用，切换到其他窗口即可暂时隐藏外部显示。");
        if (exit) printf("退出外部显示  %s%s\n", exit->label, exit == exitKeys ? "" : "  (备用)");
        else puts("退出快捷键不可用，请在控制台按 Ctrl+C 或关闭控制台退出外部显示。");
    }
    DisplayHotkeys(const DisplayHotkeys&) = delete;
    ~DisplayHotkeys() {
        if (pause) UnregisterHotKey(nullptr, 1);
        if (exit) UnregisterHotKey(nullptr, 2);
        if (rate) UnregisterHotKey(nullptr, 3);
    }
};
