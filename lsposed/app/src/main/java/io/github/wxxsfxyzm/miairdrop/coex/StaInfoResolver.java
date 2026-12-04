package io.github.wxxsfxyzm.miairdrop.coex;

import java.lang.reflect.Method;
import java.lang.reflect.Modifier;

import org.luckypray.dexkit.DexKitBridge;
import org.luckypray.dexkit.query.FindClass;
import org.luckypray.dexkit.query.FindMethod;
import org.luckypray.dexkit.query.matchers.ClassMatcher;
import org.luckypray.dexkit.query.matchers.MethodMatcher;
import org.luckypray.dexkit.result.ClassData;
import org.luckypray.dexkit.result.MethodData;

/**
 * Resolves Xiaomi Share's WifiConflictManager STA snapshot factory
 * (5.5.0: {@code La/s0;->a(Landroid/net/wifi/WifiInfo;)La/s0;}) by strings and
 * signatures, never by obfuscated names:
 * <ul>
 * <li>the snapshot class's toString uses "WifiStaInfo(bssid=";</li>
 * <li>the factory is its only static method taking WifiInfo and returning it;</li>
 * <li>the AWDL handoff method (string "WiFi disconnect requested for AWDL
 * handoff") lives in a class that calls the factory.</li>
 * </ul>
 */
final class StaInfoResolver {
    private static final String STA_INFO = "WifiStaInfo(bssid=";
    private static final String HANDOFF = "WiFi disconnect requested for AWDL handoff";
    private static final String WIFI_INFO = "android.net.wifi.WifiInfo";
    private static boolean libraryLoaded;

    private StaInfoResolver() {}

    static Method resolve(String apkPath, ClassLoader loader) throws Exception {
        try (DexKitBridge bridge = open(apkPath)) {
            ClassData info = unique(bridge.findClass(FindClass.create().matcher(
                    ClassMatcher.create().usingStrings(STA_INFO))), "sta info class");
            MethodData factory = unique(bridge.findMethod(FindMethod.create().matcher(
                    MethodMatcher.create().declaredClass(info.getName())
                            .modifiers(Modifier.STATIC).returnType(info.getName())
                            .paramTypes(WIFI_INFO))), "sta info factory");
            MethodData handoff = unique(bridge.findMethod(FindMethod.create().matcher(
                    MethodMatcher.create().usingStrings(HANDOFF).returnType("boolean")
                            .paramCount(0))), "awdl handoff");
            int callers = 0;
            for (MethodData ignored : bridge.findMethod(FindMethod.create().matcher(
                    MethodMatcher.create().declaredClass(handoff.getDeclaredClassName())
                            .addInvoke(MethodMatcher.create().descriptor(factory.getDescriptor())))))
                callers++;
            if (callers == 0)
                throw new IllegalStateException("handoff class does not read the sta info factory");
            Method method = factory.getMethodInstance(loader);
            if (!Modifier.isStatic(method.getModifiers()) || method.getParameterCount() != 1
                    || !method.getParameterTypes()[0].getName().equals(WIFI_INFO)
                    || !method.getReturnType().getName().equals(info.getName()))
                throw new IllegalStateException("reflected factory differs: " + method);
            method.setAccessible(true);
            return method;
        }
    }

    static DexKitBridge open(String apkPath) {
        try {
            return DexKitBridge.create(apkPath);
        } catch (UnsatisfiedLinkError missing) {
            synchronized (StaInfoResolver.class) {
                if (!libraryLoaded) {
                    System.loadLibrary("dexkit");
                    libraryLoaded = true;
                }
            }
            return DexKitBridge.create(apkPath);
        }
    }

    static <T> T unique(Iterable<T> results, String role) {
        T match = null;
        int count = 0;
        for (T result : results) {
            match = result;
            count++;
        }
        if (count != 1) throw new IllegalStateException(role + " matches=" + count);
        return match;
    }
}
