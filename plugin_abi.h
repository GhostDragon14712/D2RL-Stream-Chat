#pragma once

// Plugin ABI declared by d2rl-streamchat.dll. Both PluginInfo and the embedded
// manifest resource take it from here so the loader's gate and the plugin agree.
//
// ABI 5 is the ABI of D2RLoader 1.4.0, which is also the first loader to offer
// ChatCommandService. /tr is registered through that service and the plugin
// patches no game code, so it has no reason to load on an older loader.
// d2rl-streamchat.cpp asserts that this matches the SDK headers' current ABI.
#define D2RL_STREAMCHAT_PLUGIN_ABI_VERSION 5
