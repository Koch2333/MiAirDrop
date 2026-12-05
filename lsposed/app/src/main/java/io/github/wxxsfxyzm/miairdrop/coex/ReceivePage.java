package io.github.wxxsfxyzm.miairdrop.coex;

import android.app.Application;
import android.content.res.Resources;
import android.util.Log;

import java.lang.reflect.Method;

import io.github.libxposed.api.XposedInterface;
import io.github.libxposed.api.XposedModule;

/**
 * The "Share with Apple devices" page becomes an information page. Runs in
 * Xiaomi Share's ":ui" process.
 *
 * Receiving no longer depends on the page (see {@link ReceiveWindow}): its
 * session start and stop methods do nothing, and its text says how to receive
 * now, and that Wi-Fi stays connected.
 */
final class ReceivePage {
    private static final String PACKAGE = "com.miui.mishare.connectivity";
    private static final String RECEIVE = "airdrop_apple_device_receive_condition_describe_os4";
    private static final String[] WLAN_NOTES = {
            "airdrop_apple_device_wlan_disconnect_note",
            "airdrop_apple_device_wlan_disconnect_note_china"};

    // Resolved once the application exists: {receive, note, note china}.
    private volatile int[] ids;

    void install(XposedModule module, String apkPath, ClassLoader loader) throws Exception {
        Method[] session = ReceivePageResolver.resolve(apkPath, loader);
        for (int i = 0; i < session.length; i++) {
            module.hook(session[i])
                    .setId(i == 0 ? "receive_page_start" : "receive_page_stop")
                    .setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                    .intercept(chain -> null);
        }
        module.hook(Resources.class.getMethod("getText", int.class))
                .setId("receive_page_text")
                .setExceptionMode(XposedInterface.ExceptionMode.PROTECTIVE)
                .intercept(chain -> {
                    int id = (int) chain.getArg(0);
                    int[] known = resolve();
                    if (known == null || (id != known[0] && id != known[1] && id != known[2]))
                        return chain.proceed();
                    boolean zh = ((Resources) chain.getThisObject()).getConfiguration()
                            .getLocales().get(0).getLanguage().equals("zh");
                    return id == known[0] ? receiveText(zh) : noteText(zh);
                });
        Log.i(CoexModule.TAG, "installed receive page hooks=" + session[0] + ", " + session[1]);
    }

    private int[] resolve() {
        int[] known = ids;
        if (known != null) return known;
        Application app = currentApplication();
        if (app == null) return null;
        Resources resources = app.getResources();
        known = new int[] {
                resources.getIdentifier(RECEIVE, "string", PACKAGE),
                resources.getIdentifier(WLAN_NOTES[0], "string", PACKAGE),
                resources.getIdentifier(WLAN_NOTES[1], "string", PACKAGE)};
        ids = known;
        return known;
    }

    private static Application currentApplication() {
        try {
            return (Application) Class.forName("android.app.ActivityThread")
                    .getMethod("currentApplication").invoke(null);
        } catch (ReflectiveOperationException error) {
            return null;
        }
    }

    /** Same two numbered items as the stock text (formatted with 1, 2). */
    private static String receiveText(boolean zh) {
        return zh
                ? "%1$d. 本机开启蓝牙，并在设置或控制中心将“小米互传”设为所有人可发现（10分钟后自动关闭），"
                        + "即可接收Apple设备通过“隔空投送”发送的文件\n"
                        + "%2$d. 另外可以在Apple设备安装并打开“小米互联服务”，确保可以在分享弹窗发现Apple设备"
                : "%1$d. Turn on Bluetooth and set Xiaomi Share to be discoverable by everyone in Settings "
                        + "or Control Center (turns off after 10 minutes) to receive files that Apple "
                        + "devices send with AirDrop\n"
                        + "%2$d. You can also install and open the Xiaomi Interconnectivity app on Apple "
                        + "devices so they can be found in the share sheet";
    }

    /** Formatted with the band (5); the text no longer uses it. */
    private static String noteText(boolean zh) {
        return zh ? "在接收或向Apple设备发送文件时，本机保持Wi-Fi网络连接"
                : "Wi-Fi stays connected while receiving files from or sending files to Apple devices";
    }
}
