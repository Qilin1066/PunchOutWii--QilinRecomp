// Public settings entry points must reject embedded string terminators.
void test_cross_game_settings() {
    punchout::Settings settings;
    std::string error;
    for (bool quoted : {false, true}) {
        std::string text = "[display]\ngpu = ";
        if (quoted) text += '"';
        text += "adapter"; text += char(0); text += "suffix";
        if (quoted) text += '"';
        text += '\n';
        if (punchout::parse_settings(text, settings, error)) { ++g_failures; std::fprintf(stderr, "accepted NUL in GPU setting\n"); }
    }
}
