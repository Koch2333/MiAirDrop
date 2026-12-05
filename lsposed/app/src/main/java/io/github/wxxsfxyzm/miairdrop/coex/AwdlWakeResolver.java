package io.github.wxxsfxyzm.miairdrop.coex;

import java.lang.reflect.Method;

import org.luckypray.dexkit.DexKitBridge;
import org.luckypray.dexkit.query.FindMethod;
import org.luckypray.dexkit.query.matchers.MethodMatcher;

/**
 * Resolves AirDropService's screen-on handler (5.5.1: {@code d(II)}, resumes
 * the BLE scanner and the mDNS advertiser) and its "Apple BLE advertisement
 * seen" handler (5.5.1: {@code a(byte[])}, starts AWDL for receiving) by their
 * log strings.
 */
final class AwdlWakeResolver {
    private static final String SERVICE = "com.xiaomi.sharop.service.AirDropService";
    private static final String SCREEN_ON = "NSD advertiser resumed (screen on)";
    private static final String BLE_SEEN = "AirDrop BLE device detected";

    /** {@code [0]} the screen-on handler, {@code [1]} the BLE handler. */
    static Method[] resolve(String apkPath, ClassLoader loader) throws Exception {
        try (DexKitBridge bridge = StaInfoResolver.open(apkPath)) {
            Method[] result = new Method[2];
            String[] strings = {SCREEN_ON, BLE_SEEN};
            for (int i = 0; i < 2; i++) {
                result[i] = StaInfoResolver.unique(bridge.findMethod(FindMethod.create()
                        .searchPackages("com.xiaomi.sharop.service")
                        .matcher(MethodMatcher.create().declaredClass(SERVICE).usingStrings(strings[i]))),
                        strings[i]).getMethodInstance(loader);
                result[i].setAccessible(true);
            }
            if (result[1].getParameterCount() != 1 || result[1].getParameterTypes()[0] != byte[].class)
                throw new IllegalStateException("unexpected BLE handler " + result[1]);
            return result;
        }
    }

    private AwdlWakeResolver() {}
}
