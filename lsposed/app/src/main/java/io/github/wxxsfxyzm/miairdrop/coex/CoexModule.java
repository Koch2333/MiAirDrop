package io.github.wxxsfxyzm.miairdrop.coex;

import android.net.wifi.WifiInfo;
import android.util.Log;

import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.util.concurrent.atomic.AtomicBoolean;

import io.github.libxposed.api.XposedInterface;
import io.github.libxposed.api.XposedModule;
import io.github.libxposed.api.XposedModuleInterface;

/**
 * Xiaomi Share AirDrop: Apple-style receiving and 5 GHz Wi-Fi coexistence.
 *
 * Receiving: AirDrop receives while Xiaomi Share is discoverable by everyone
 * (its own 10 minute switch, in Settings or the Control Center tile), not while
 * the receive page is open ({@link ReceiveWindow}, {@link ReceivePage}).
 *
 * Wi-Fi:
 * Xiaomi Share's WifiConflictManager decides every STA/AWDL conflict (start
 * handoff, post-start recheck, "5GHz STA connected while AWDL is active",
 * both send paths) from one STA snapshot built from WifiInfo. When the STA is
 * on 5 GHz this hook reports a 2.4 GHz frequency in that snapshot only, so the
 * app sees no conflict and never disconnects. The real connection is untouched;
 * the MiAirDrop driver runs AWDL beside it with firmware MCC
 * (qca_cld3_peach_v2 parameter wonder_allow_mcc).
 */
public final class CoexModule extends XposedModule {
    static final String TAG = "MiAirDropCoex";
    private static final String PACKAGE = "com.miui.mishare.connectivity";
    private static final int MASKED_FREQUENCY = 2412;

    private static final String UI_PROCESS = PACKAGE + ":ui";

    private final AtomicBoolean installed = new AtomicBoolean();
    private volatile Field frequencyField;
    private volatile int lastMasked;
    private String processName;

    @Override
    public void onModuleLoaded(XposedModuleInterface.ModuleLoadedParam param) {
        processName = param.getProcessName();
    }

    @Override
    public void onPackageReady(XposedModuleInterface.PackageReadyParam param) {
        if (!PACKAGE.equals(param.getPackageName()) || !param.isFirstPackage()
                || !installed.compareAndSet(false, true))
            return;
        // MiShareService, AirDropService and AwdlManager run in the main
        // process; the receive page runs in ":ui".
        if (PACKAGE.equals(processName)) {
            installStaHook(param);
            try {
                new ReceiveWindow().install(this, param.getApplicationInfo().sourceDir,
                        param.getClassLoader());
            } catch (Throwable error) {
                Log.e(TAG, "receive window install failed", error);
            }
        } else if (UI_PROCESS.equals(processName)) {
            try {
                new ReceivePage().install(this, param.getApplicationInfo().sourceDir,
                        param.getClassLoader());
            } catch (Throwable error) {
                Log.e(TAG, "receive page install failed; the stock receive page stays", error);
            }
        }
    }

    private void installStaHook(XposedModuleInterface.PackageReadyParam param) {
        try {
            Method factory = StaInfoResolver.resolve(param.getApplicationInfo().sourceDir,
                    param.getClassLoader());
            hook(factory)
                    .setId("sta_info_factory")
                    .setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> mask(chain.proceed(), (WifiInfo) chain.getArg(0)));
            Log.i(TAG, "installed hook=" + factory);
        } catch (Throwable error) {
            Log.e(TAG, "install failed; Xiaomi Share keeps its stock 5GHz handoff", error);
        }
    }

    private Object mask(Object snapshot, WifiInfo info) {
        if (snapshot == null || info == null) return snapshot;
        int frequency = info.getFrequency();
        if (frequency < 5000 || frequency >= 6000) return snapshot;
        try {
            Field field = frequencyField(snapshot, frequency, info.getNetworkId());
            // The disconnected sentinel carries no live frequency and never matches.
            if (field == null || field.getInt(snapshot) != frequency) return snapshot;
            field.setInt(snapshot, MASKED_FREQUENCY);
            if (lastMasked != frequency) {
                lastMasked = frequency;
                Log.i(TAG, "5GHz STA kept for AWDL (" + frequency + " MHz reported as "
                        + MASKED_FREQUENCY + ")");
            }
        } catch (Throwable error) {
            Log.e(TAG, "mask failed", error);
        }
        return snapshot;
    }

    /** The one int field holding the live frequency (not the network id). */
    private Field frequencyField(Object snapshot, int frequency, int networkId)
            throws IllegalAccessException {
        Field cached = frequencyField;
        if (cached != null) return cached;
        Field match = null;
        int count = 0;
        for (Field field : snapshot.getClass().getDeclaredFields()) {
            if (Modifier.isStatic(field.getModifiers()) || field.getType() != int.class) continue;
            field.setAccessible(true);
            if (field.getInt(snapshot) == frequency && frequency != networkId) {
                match = field;
                count++;
            }
        }
        if (count != 1) {
            Log.w(TAG, "frequency field matches=" + count);
            return null;
        }
        frequencyField = match;
        return match;
    }
}
