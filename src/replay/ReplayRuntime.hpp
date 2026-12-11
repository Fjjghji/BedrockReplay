#pragma once

namespace bedrocktools::replay {

class ReplayRuntime {
public:
    static ReplayRuntime& get();
    bool install();
    void uninstall();
    void setEnabled(bool enabled);
    bool enabled() const noexcept;
    static void rearmCrashLogger();

private:
    bool mInstalled{};
};

}
