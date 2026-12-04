package io.github.wxxsfxyzm.miairdrop.coex;

import android.net.wifi.WifiInfo;
import android.util.Log;
import android.view.View;
import android.view.ViewGroup;

import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.util.Collections;
import java.util.Map;
import java.util.Set;
import java.util.WeakHashMap;
import java.util.concurrent.atomic.AtomicBoolean;

import io.github.libxposed.api.XposedInterface;
import io.github.libxposed.api.XposedModule;
import io.github.libxposed.api.XposedModuleInterface;

/**
 * Keeps 5 GHz Wi-Fi during Xiaomi Share AirDrop.
 *
 * Xiaomi Share's WifiConflictManager decides every STA/AWDL conflict (start
 * handoff, post-start recheck, "5GHz STA connected while AWDL is active",
 * both send paths) from one STA snapshot built from WifiInfo. When the STA is
 * on 5 GHz this hook reports a 2.4 GHz frequency in that snapshot only, so the
 * app sees no conflict and never disconnects. The real connection is untouched;
 * the MiAirDrop driver runs AWDL beside it with firmware MCC
 * (qca_cld3_peach_v2 parameter wonder_allow_mcc).
 *
 * The AirDrop settings page's note that the 5 GHz connection will be dropped is
 * hidden, since it no longer is.
 */
public final class CoexModule extends XposedModule {
    static final String TAG = "MiAirDropCoex";
    private static final String PACKAGE = "com.miui.mishare.connectivity";
    private static final int MASKED_FREQUENCY = 2412;

    private static final String UI_PROCESS = PACKAGE + ":ui";

    private final AtomicBoolean installed = new AtomicBoolean();
    // Touched on the UI thread only (preference setup and binding).
    private final Set<Object> notes = Collections.newSetFromMap(new WeakHashMap<>());
    private final Map<View, Integer> hiddenHeights = new WeakHashMap<>();
    private volatile Field itemViewField;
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
        // AirDropService and AwdlManager run in the main process; the settings
        // page that shows the 5 GHz disconnect note runs in ":ui".
        if (PACKAGE.equals(processName)) installStaHook(param);
        else if (UI_PROCESS.equals(processName)) installNoteHook(param);
    }

    private void installNoteHook(XposedModuleInterface.PackageReadyParam param) {
        try {
            Method[] note = WlanNoteResolver.resolve(param.getApplicationInfo().sourceDir,
                    param.getClassLoader());
            hook(note[0])
                    .setId("wlan_note_text")
                    .setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        notes.add(chain.getThisObject());
                        return chain.proceed();
                    });
            hook(note[1])
                    .setId("wlan_note_bind")
                    .setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> {
                        Object result = chain.proceed();
                        showRow(chain.getArg(0), !notes.contains(chain.getThisObject()));
                        return result;
                    });
            Log.i(TAG, "installed note hooks=" + note[0] + ", " + note[1]);
        } catch (Throwable error) {
            Log.e(TAG, "note hook install failed; the 5GHz disconnect note stays", error);
        }
    }

    /** Hides the note's row; rows are recycled, so other rows are shown again. */
    private void showRow(Object holder, boolean show) throws ReflectiveOperationException {
        View row = itemView(holder);
        if (row == null) return;
        ViewGroup.LayoutParams params = row.getLayoutParams();
        if (show) {
            Integer height = hiddenHeights.remove(row);
            if (height == null) return;
            row.setVisibility(View.VISIBLE);
            if (params != null) {
                params.height = height;
                row.setLayoutParams(params);
            }
            return;
        }
        if (!hiddenHeights.containsKey(row))
            hiddenHeights.put(row, params != null ? params.height
                    : ViewGroup.LayoutParams.WRAP_CONTENT);
        row.setVisibility(View.GONE);
        if (params != null) {
            params.height = 0;
            row.setLayoutParams(params);
        }
    }

    /** RecyclerView.ViewHolder's public final itemView. */
    private View itemView(Object holder) throws IllegalAccessException {
        Field field = itemViewField;
        if (field == null) {
            for (Class<?> type = holder.getClass(); type != null && field == null;
                    type = type.getSuperclass()) {
                for (Field candidate : type.getDeclaredFields()) {
                    int modifiers = candidate.getModifiers();
                    if (candidate.getType() == View.class && Modifier.isPublic(modifiers)
                            && Modifier.isFinal(modifiers) && !Modifier.isStatic(modifiers)) {
                        field = candidate;
                        break;
                    }
                }
            }
            if (field == null) {
                Log.w(TAG, "itemView field not found in " + holder.getClass());
                return null;
            }
            field.setAccessible(true);
            itemViewField = field;
        }
        return (View) field.get(holder);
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
