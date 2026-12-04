-dontobfuscate

# LSPosed loads this entry from META-INF/xposed/java_init.list.
-keep class io.github.wxxsfxyzm.miairdrop.coex.CoexModule {
    public <init>();
    public void onModuleLoaded(io.github.libxposed.api.XposedModuleInterface$ModuleLoadedParam);
    public void onPackageReady(io.github.libxposed.api.XposedModuleInterface$PackageReadyParam);
}
