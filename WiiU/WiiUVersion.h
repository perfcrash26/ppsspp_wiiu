#pragma once
// The Wii U build's version line, shown on the startup logo screen (UI/MiscScreens.cpp): the PPSSPP release it is
// based on, the Exp level being built (CMake WIIU_LEVEL) with " diag" in diag builds, and the build (commits since the
// release, commit) from the git version ("v1.20.4-36-g9e706eb6e1[-dirty]"), so a photo of the screen names the build.
// Portable (unit test WiiUVersionLine).
#include <string>

inline std::string WiiUVersionLine(const std::string &gitVersion, const std::string &level, bool diag) {
	std::string v = gitVersion;
	if (v.size() > 6 && v.compare(v.size() - 6, 6, "-dirty") == 0)
		v.resize(v.size() - 6);
	if (!v.empty() && v[0] == 'v')
		v.erase(0, 1);
	std::string base = v, build;
	// "<base>-<count>-g<hash>": the base itself may hold dashes, so parse from the end
	const size_t g = v.rfind("-g");
	if (g != std::string::npos && g > 0) {
		const size_t dash = v.rfind('-', g - 1);
		const std::string count = dash == std::string::npos ? "" : v.substr(dash + 1, g - dash - 1);
		const std::string hash = v.substr(g + 2);
		bool digits = !count.empty() && !hash.empty();
		for (char c : count)
			digits = digits && c >= '0' && c <= '9';
		if (digits) {
			base = v.substr(0, dash);
			build = "(build " + count + ", " + hash.substr(0, 9) + ")";
		}
	}
	if (base.empty())
		base = "dev";
	std::string line = "Version " + base + "  " + (level.empty() ? std::string("dev") : level);
	if (diag)
		line += " diag";
	if (!build.empty())
		line += "  " + build;
	return line;
}
