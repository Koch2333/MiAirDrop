package io.github.wxxsfxyzm.miairdrop.coex;

import java.lang.reflect.Method;
import java.lang.reflect.Modifier;

import org.luckypray.dexkit.DexKitBridge;
import org.luckypray.dexkit.query.FindMethod;
import org.luckypray.dexkit.query.matchers.MethodMatcher;
import org.luckypray.dexkit.result.MethodData;

/**
 * Resolves the AirDrop settings page's "will temporarily disconnect 5 GHz WLAN"
 * note (5.5.1: {@code MiShareAirDropSettingActivity$a->f3()} sets it through
 * {@code DescPreference->o1(String)}) by strings and signatures:
 * <ul>
 * <li>the page setup method uses "pref_key_airdrop_apple_device_wlan_disconnect_note";</li>
 * <li>the note setter is the only {@code (String)V} method it invokes;</li>
 * <li>the bind method is the setter class's only void one-object-argument method
 * other than the setter.</li>
 * </ul>
 */
final class WlanNoteResolver {
    private static final String NOTE_KEY = "pref_key_airdrop_apple_device_wlan_disconnect_note";

    /** {@code [0]} the text setter, {@code [1]} onBindViewHolder. */
    static Method[] resolve(String apkPath, ClassLoader loader) throws Exception {
        try (DexKitBridge bridge = StaInfoResolver.open(apkPath)) {
            MethodData page = StaInfoResolver.unique(bridge.findMethod(FindMethod.create().matcher(
                    MethodMatcher.create().usingStrings(NOTE_KEY))), "wlan note page");
            MethodData setter = null;
            int count = 0;
            for (MethodData invoke : page.getInvokes()) {
                if (invoke.isMethod() && "void".equals(invoke.getReturnTypeName())
                        && invoke.getParamTypeNames().size() == 1
                        && "java.lang.String".equals(invoke.getParamTypeNames().get(0))) {
                    setter = invoke;
                    count++;
                }
            }
            if (count != 1) throw new IllegalStateException("wlan note setter matches=" + count);
            Method set = setter.getMethodInstance(loader);
            Method bind = null;
            count = 0;
            for (Method method : set.getDeclaringClass().getDeclaredMethods()) {
                if (method.equals(set) || Modifier.isStatic(method.getModifiers())
                        || method.getReturnType() != void.class || method.getParameterCount() != 1
                        || method.getParameterTypes()[0].isPrimitive()
                        || method.getParameterTypes()[0] == String.class) continue;
                bind = method;
                count++;
            }
            if (count != 1) throw new IllegalStateException("wlan note bind matches=" + count);
            set.setAccessible(true);
            bind.setAccessible(true);
            return new Method[] {set, bind};
        }
    }

    private WlanNoteResolver() {}
}
