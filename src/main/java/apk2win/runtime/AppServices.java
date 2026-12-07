package apk2win.runtime;

import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ResolveInfo;
import android.os.Handler;
import android.os.Looper;
import java.util.HashMap;
import java.util.Map;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.android.controller.ServiceController;

/**
 * Minimal service host. Robolectric only records startService() intents - it never instantiates the
 * service - so anything an app does in a service never runs. F-Droid's install flow lives entirely
 * in AppInstallService (a foreground service), so tapping "Install" just sat at "Preparing
 * installation..." forever. Services here are created on the caller's thread (the main looper) and
 * kept alive until stopService().
 */
final class AppServices {
    private static final Map<String, ServiceController<Service>> RUNNING = new HashMap<>();
    private static int nextStartId = 1;

    private AppServices() {}

    static ComponentName start(Intent intent) {
        ResolveInfo info = RuntimeEnvironment.getApplication()
                .getPackageManager().resolveService(intent, 0);
        if (info == null || info.serviceInfo == null || info.serviceInfo.name == null) {
            System.err.println("[apk2win] no service for intent: " + intent);
            return null;
        }
        String name = info.serviceInfo.name;
        ComponentName component = new ComponentName(info.serviceInfo.packageName, name);
        // Services belong to the main thread, and Robolectric refuses to build one anywhere else.
        // startService from a worker thread therefore only enqueues the work, like the platform.
        if (Looper.myLooper() == Looper.getMainLooper()) {
            startOnMainThread(name, intent);
        } else {
            new Handler(Looper.getMainLooper()).post(() -> startOnMainThread(name, intent));
        }
        return component;
    }

    private static void startOnMainThread(String name, Intent intent) {
        try {
            @SuppressWarnings("unchecked")
            ServiceController<Service> controller = RUNNING.get(name);
            if (controller == null) {
                Class<?> type = Class.forName(name, false,
                        RuntimeEnvironment.getApplication().getClassLoader());
                Service service = (Service) type.getDeclaredConstructor().newInstance();
                controller = ServiceController.of(service, intent);
                controller.create();
                RUNNING.put(name, controller);
            } else {
                controller.withIntent(intent);
            }
            controller.startCommand(0, nextStartId++);
            System.out.println("[apk2win] service started " + name);
        } catch (Throwable t) {
            System.err.println("[apk2win] service start failed: " + name + ": " + t);
            t.printStackTrace();
        }
    }

    /**
     * Robolectric's bindService only replays the intent and calls
     * {@code onServiceConnected(name, null)}; Termux dereferences that binder in its first
     * statement and dies. Bind to the real instance instead: create it like startService does,
     * ask it for its binder, and hand that over on the main thread.
     */
    static boolean bind(Intent intent, android.content.ServiceConnection connection, int flags) {
        ResolveInfo info = RuntimeEnvironment.getApplication()
                .getPackageManager().resolveService(intent, 0);
        if (info == null || info.serviceInfo == null || info.serviceInfo.name == null) {
            System.err.println("[apk2win] no service to bind: " + intent);
            return false;
        }
        String name = info.serviceInfo.name;
        ComponentName component = new ComponentName(info.serviceInfo.packageName, name);
        new Handler(Looper.getMainLooper()).post(() -> {
            try {
                ServiceController<Service> controller = RUNNING.get(name);
                if (controller == null) {
                    Class<?> type = Class.forName(name, false,
                            RuntimeEnvironment.getApplication().getClassLoader());
                    Service service = (Service) type.getDeclaredConstructor().newInstance();
                    controller = ServiceController.of(service, intent);
                    controller.create();
                    RUNNING.put(name, controller);
                }
                android.os.IBinder binder = controller.get().onBind(intent);
                System.out.println("[apk2win] service bound " + name + " -> " + binder);
                connection.onServiceConnected(component, binder);
            } catch (Throwable t) {
                System.err.println("[apk2win] service bind failed: " + name + ": " + t);
                t.printStackTrace();
            }
        });
        return true;
    }

    static boolean stop(Intent intent) {
        ComponentName component = intent.getComponent();
        if (component == null) return false;
        ServiceController<Service> controller = RUNNING.remove(component.getClassName());
        if (controller == null) return false;
        try {
            controller.destroy();
            System.out.println("[apk2win] service stopped " + component.getClassName());
        } catch (Throwable t) {
            System.err.println("[apk2win] service stop failed: " + t);
        }
        return true;
    }

    static void stopAll() {
        for (ServiceController<Service> controller : RUNNING.values()) {
            try {
                controller.destroy();
            } catch (Throwable ignored) {
                // the app already took the service down
            }
        }
        RUNNING.clear();
    }
}
