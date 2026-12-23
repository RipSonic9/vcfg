GnmSubmitCommandBuffersForWorkload);
    HOOK32(sceGnmSubmitDone);
    HOOK32(sceGnmSubmitAndFlipCommandBuffers);
    HOOK32(sceGnmSubmitAndFlipCommandBuffersForWorkload);
    out("hooks ok\n");
    return 0;
}

s32 attr_public plugin_unload(s32 argc, const char *argv[]) { (void)argc; (void)argv; return 0; }
s32 attr_module_hidden module_start(s64 argc, const void *args) { (void)argc; (void)args; return 0; }
s32 attr_module_hidden module_stop(s64 argc, const void *args) { (void)argc; (void)args; return 0; }
