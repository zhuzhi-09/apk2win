package com.wkernel.host;

import android.content.ComponentName;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ProviderInfo;
import android.content.pm.ResolveInfo;
import android.content.pm.ServiceInfo;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.graphics.Point;
import android.graphics.Rect;
import android.os.Binder;
import android.os.Bundle;
import android.os.IBinder;
import android.os.IInterface;

import java.lang.reflect.Array;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

/**
 * In-process fake Android binder services installed into ServiceManager.sCache so real
 * framework classes (ActivityThread, ViewRootImpl, DisplayManagerGlobal, Resources) can run
 * standalone without system_server.
 */
public final class FakeServices {
    static volatile Configuration sConfig;
    static volatile PackageInfo sPackageInfo;
    static volatile ApplicationInfo sAppInfo;
    static volatile ActivityInfo sDefaultActivity;

    private static final Set<String> LOGGED = Collections.synchronizedSet(new HashSet<String>());
    private static int sW = 540;
    private static int sH = 960;
    private static int sDpi = 240;

    private FakeServices() {}

    private static byte[] sBatteryStats;

    /** A full battery on a charger (no battery service here). */
    static android.content.Intent batteryIntent() {
        android.content.Intent i = new android.content.Intent(android.content.Intent.ACTION_BATTERY_CHANGED);
        i.putExtra("present", true);
        i.putExtra("level", 100);
        i.putExtra("scale", 100);
        i.putExtra("status", 5); // BATTERY_STATUS_FULL
        i.putExtra("health", 2); // BATTERY_HEALTH_GOOD
        i.putExtra("plugged", 1); // BATTERY_PLUGGED_AC
        i.putExtra("voltage", 4200);
        i.putExtra("temperature", 250);
        i.putExtra("technology", "Li-ion");
        return i;
    }

    public static void setConfig(Configuration cfg) {
        if (cfg != null) {
            sConfig = cfg;
            if (sRemote) {
                android.os.Parcel d = android.os.Parcel.obtain();
                try {
                    d.writeInterfaceToken(CONTROL);
                    d.writeParcelable(cfg, 0);
                    android.os.Parcel r = android.os.Parcel.obtain();
                    try {
                        controlCall(CTL_SET_CONFIG, d, r);
                    } finally {
                        r.recycle();
                    }
                } finally {
                    d.recycle();
                }
            }
        }
    }

    public static Configuration getConfig() {
        Configuration c = sConfig;
        if (c != null) {
            return c;
        }
        try {
            return Resources.getSystem().getConfiguration();
        } catch (Throwable ignored) {
            return new Configuration();
        }
    }

    /**
     * Records the running package. In mode 2 it is registered with the system process,
     * which assigns the app its own uid; the process then drops root and switches to it.
     */
    public static void registerPackage(PackageInfo pi, ApplicationInfo ai, ActivityInfo activeAct) {
        sPackageInfo = pi;
        sAppInfo = ai;
        sDefaultActivity = activeAct;
        if (sRemote) {
            android.os.Parcel d = android.os.Parcel.obtain();
            android.os.Parcel r = android.os.Parcel.obtain();
            try {
                d.writeInterfaceToken(CONTROL);
                d.writeParcelable(pi, 0);
                d.writeParcelable(ai, 0);
                d.writeParcelable(activeAct, 0);
                controlCall(CTL_REGISTER_PACKAGE, d, r);
                int uid = r.readInt();
                android.system.Os.setgid(uid);
                android.system.Os.setuid(uid);
                ai.uid = uid;
                if (pi.applicationInfo != null) pi.applicationInfo.uid = uid;
                if (activeAct != null && activeAct.applicationInfo != null) {
                    activeAct.applicationInfo.uid = uid;
                }
                System.err.println("[wkhost] running as uid " + android.os.Process.myUid());
            } catch (android.system.ErrnoException e) {
                throw new IllegalStateException(e);
            } finally {
                d.recycle();
                r.recycle();
            }
        }
    }

    // ---- Package registry (all processes; filled by the system process's /data/app scan) ----

    static final class Pkg {
        PackageInfo pi;
        String apk;
        String launcher;
        String home;
    }

    private static final Map<String, Pkg> PKGS = new java.util.LinkedHashMap<String, Pkg>();

    /** Registers a scanned APK; the system process gives it its uid right away. */
    public static void addPackage(PackageInfo pi, String apk, String launcher, String home) {
        Pkg k = new Pkg();
        k.pi = pi;
        k.apk = apk;
        k.launcher = launcher;
        k.home = home;
        pi.applicationInfo.uid = uidFor(pi.packageName);
        synchronized (PKGS) {
            PKGS.put(pi.packageName, k);
        }
    }

    public static int packageCount() {
        synchronized (PKGS) {
            return PKGS.size();
        }
    }

    private static List<Pkg> allPkgs() {
        List<Pkg> out;
        synchronized (PKGS) {
            out = new ArrayList<Pkg>(PKGS.values());
        }
        PackageInfo cur = sPackageInfo;
        if (cur != null) {
            boolean found = false;
            for (Pkg k : out) {
                if (k.pi.packageName.equals(cur.packageName)) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                Pkg k = new Pkg();
                k.pi = cur;
                k.launcher = sDefaultActivity == null ? null : sDefaultActivity.name;
                out.add(k);
            }
        }
        return out;
    }

    /**
     * Fills in the APK's signing certificates (read once, without verifying the whole APK).
     * Hardening shells compare them against the expected ones; a null array crashes them.
     */
    @SuppressWarnings("deprecation")
    private static void addSignatures(PackageInfo pi) {
        if (pi.signatures != null || pi.applicationInfo == null || pi.applicationInfo.sourceDir == null) {
            return;
        }
        synchronized (pi) {
            if (pi.signatures != null) return;
            try {
                android.content.pm.PackageParser.Package p = new android.content.pm.PackageParser()
                        .parsePackage(new java.io.File(pi.applicationInfo.sourceDir), 0);
                android.content.pm.PackageParser.collectCertificates(p, true /* skip verify */);
                pi.signingInfo = new android.content.pm.SigningInfo(p.mSigningDetails);
                pi.signatures = p.mSigningDetails.signatures;
            } catch (Throwable t) {
                System.err.println("[wkhost] warn: signatures of " + pi.packageName + ": " + t);
            }
        }
    }

    private static PackageInfo findPi(String name) {
        if (name == null) return null;
        PackageInfo cur = sPackageInfo;
        if (cur != null && name.equals(cur.packageName)) return cur;
        synchronized (PKGS) {
            Pkg k = PKGS.get(name);
            return k == null ? null : k.pi;
        }
    }

    private static ActivityInfo findActivity(PackageInfo pi, String cls) {
        if (pi == null || pi.activities == null || cls == null) return null;
        for (ActivityInfo a : pi.activities) {
            if (cls.equals(a.name)) {
                if (a.applicationInfo == null) a.applicationInfo = pi.applicationInfo;
                return a;
            }
        }
        return null;
    }

    @SuppressWarnings("deprecation")
    private static android.content.pm.UserInfo ownerUser() {
        android.content.pm.UserInfo u = new android.content.pm.UserInfo(0, "Owner",
                android.content.pm.UserInfo.FLAG_PRIMARY | android.content.pm.UserInfo.FLAG_ADMIN
                        | android.content.pm.UserInfo.FLAG_FULL);
        u.serialNumber = 0;
        u.profileGroupId = 0;
        return u;
    }

    private static ResolveInfo resolveInfo(ActivityInfo a) {
        ResolveInfo ri = new ResolveInfo();
        ri.activityInfo = a;
        return ri;
    }

    // ---- System process: starting app processes -----------------------------------------

    /** True in the mode 2 system process. */
    static volatile boolean sSystem;
    private static String sChildSize = "540x960";
    private static int sChildDpi = 240;
    private static List<String> sChildFlags = new ArrayList<String>();
    /** Package name -> its running process. */
    private static final Map<String, java.lang.Process> RUNNING = new HashMap<String, java.lang.Process>();

    public static void setChildArgs(String size, int dpi, List<String> flags) {
        sSystem = true;
        sChildSize = size;
        sChildDpi = dpi;
        sChildFlags = flags;
    }

    /** Boot: start the home screen (the package with a CATEGORY_HOME activity). */
    public static void startHome(String pkg) {
        android.content.Intent home = new android.content.Intent(android.content.Intent.ACTION_MAIN)
                .addCategory(android.content.Intent.CATEGORY_HOME);
        if (pkg != null) {
            home.setPackage(pkg);
        }
        startApp(home);
    }

    /**
     * startActivity from any app: resolve the target and, if its package is not running yet,
     * start it as a new process (forked here, then turned into a copy of the zygote snapshot
     * by execve("/dev/wkzygote")). Returns an ActivityManager.START_* code.
     */
    static int startApp(android.content.Intent intent) {
        Pkg target = null;
        String cls = null;
        boolean home = intent.hasCategory(android.content.Intent.CATEGORY_HOME);
        synchronized (PKGS) {
            if (intent.getComponent() != null) {
                target = PKGS.get(intent.getComponent().getPackageName());
                cls = intent.getComponent().getClassName();
            } else {
                for (Pkg k : PKGS.values()) {
                    if (intent.getPackage() != null && !intent.getPackage().equals(k.pi.packageName)) {
                        continue;
                    }
                    String c = home ? k.home : k.launcher;
                    if (c != null) {
                        target = k;
                        cls = c;
                        break;
                    }
                }
            }
        }
        if (target == null) {
            System.err.println("[wkhost] system: no app for " + intent);
            return -91; // START_CLASS_NOT_FOUND
        }
        final String pkg = target.pi.packageName;
        synchronized (RUNNING) {
            java.lang.Process running = RUNNING.get(pkg);
            if (running != null) {
                System.err.println("[wkhost] system: " + pkg + " already running");
                return 2; // START_TASK_TO_FRONT
            }
            List<String> cmd = new ArrayList<String>();
            cmd.add("/dev/wkzygote");
            cmd.add(target.apk);
            cmd.add("--remote");
            if (cls != null) {
                cmd.add("--activity");
                cmd.add(cls);
            }
            cmd.add("--size");
            cmd.add(sChildSize);
            cmd.add("--density");
            cmd.add(String.valueOf(sChildDpi));
            cmd.addAll(sChildFlags);
            long t0 = android.os.SystemClock.uptimeMillis();
            final java.lang.Process proc;
            try {
                proc = new ProcessBuilder(cmd).inheritIO().start();
            } catch (java.io.IOException e) {
                System.err.println("[wkhost] system: cannot start " + pkg + ": " + e);
                return -96; // START_CANCELED
            }
            System.err.println("[wkhost] system: started " + pkg + "/" + cls + " in "
                    + (android.os.SystemClock.uptimeMillis() - t0) + " ms");
            RUNNING.put(pkg, proc);
            Thread reaper = new Thread("wk-reap-" + pkg) {
                @Override
                public void run() {
                    int code = -1;
                    try {
                        code = proc.waitFor();
                    } catch (InterruptedException ignored) {
                    }
                    synchronized (RUNNING) {
                        RUNNING.remove(pkg);
                    }
                    System.err.println("[wkhost] system: " + pkg + " exited (" + code + ")");
                }
            };
            reaper.setDaemon(true);
            reaper.start();
        }
        return 0; // START_SUCCESS
    }

    /** System process: package name -> uid of the apps registered so far. */
    private static final Map<String, Integer> UIDS = new HashMap<String, Integer>();
    private static final int FIRST_APPLICATION_UID = 10000;

    private static synchronized int uidFor(String pkg) {
        Integer u = UIDS.get(pkg);
        if (u == null) {
            u = FIRST_APPLICATION_UID + UIDS.size();
            UIDS.put(pkg, u);
        }
        return u;
    }

    // ---- Mode 2: the fake services live in one resident system process -------------------

    /** Service name / interface token of the control binder the system process publishes. */
    static final String CONTROL = "wkhost";
    static final int CTL_REGISTER_PACKAGE = IBinder.FIRST_CALL_TRANSACTION;
    static final int CTL_SET_CONFIG = IBinder.FIRST_CALL_TRANSACTION + 1;

    /** Server ends of the input channels handed to windows (kept open). */
    static final List<android.view.InputChannel> SERVER_CHANNELS =
            Collections.synchronizedList(new ArrayList<android.view.InputChannel>());

    /** True in an app process that uses the services of the system process. */
    static volatile boolean sRemote;

    private static final String[][] SERVICES = new String[][] {
        {"window", "android.view.IWindowManager"},
        {"display", "android.hardware.display.IDisplayManager"},
        {"color_display", "android.hardware.display.IColorDisplayManager"},
        {"package", "android.content.pm.IPackageManager"},
        {"permissionmgr", "android.permission.IPermissionManager"},
        {"appops", "com.android.internal.app.IAppOpsService"},
        {"user", "android.os.IUserManager"},
        {"activity", "android.app.IActivityManager"},
        {"activity_task", "android.app.IActivityTaskManager"},
        {"input_method", "com.android.internal.view.IInputMethodManager"},
        {"input", "android.hardware.input.IInputManager"},
        {"uimode", "android.app.IUiModeManager"},
        {"power", "android.os.IPowerManager"},
        {"accessibility", "android.view.accessibility.IAccessibilityManager"},
        {"connectivity", "android.net.IConnectivityManager"},
        {"audio", "android.media.IAudioService"},
        {"clipboard", "android.content.IClipboard"},
        {"notification", "android.app.INotificationManager"},
        {"autofill", "android.view.autofill.IAutoFillManager"},
        {"content_capture", "android.view.contentcapture.IContentCaptureManager"},
        {"statusbar", "com.android.internal.statusbar.IStatusBarService"},
        {"graphicsstats", "android.view.IGraphicsStats"},
        {"textservices", "com.android.internal.textservice.ITextServicesManager"},
        {"uri_grants", "android.app.IUriGrantsManager"},
        {"vibrator", "android.os.IVibratorService"},
        {"overlay", "android.content.om.IOverlayManager"},
        {"mount", "android.os.storage.IStorageManager"},
        // Needed by system apps (Launcher3, Settings, ...).
        {"content", "android.content.IContentService"},
        {"wallpaper", "android.app.IWallpaperManager"},
        {"launcherapps", "android.content.pm.ILauncherApps"},
        {"shortcut", "android.content.pm.IShortcutService"},
        {"appwidget", "com.android.internal.appwidget.IAppWidgetService"},
        {"usagestats", "android.app.usage.IUsageStatsManager"},
        {"role", "android.app.role.IRoleManager"},
        {"device_policy", "android.app.admin.IDevicePolicyManager"},
        {"deviceidle", "android.os.IDeviceIdleController"},
        {"alarm", "android.app.IAlarmManager"},
        {"jobscheduler", "android.app.job.IJobScheduler"},
        {"crossprofileapps", "android.content.pm.ICrossProfileApps"},
        {"batteryproperties", "android.os.IBatteryPropertiesRegistrar"},
        {"batterystats", "com.android.internal.app.IBatteryStats"},
        {"trust", "android.app.trust.ITrustManager"},
        {"lock_settings", "com.android.internal.widget.ILockSettings"},
        {"thermalservice", "android.os.IThermalService"},
        {"location", "android.location.ILocationManager"},
        {"sensor_privacy", "android.hardware.ISensorPrivacyManager"},
        {"network_management", "android.os.INetworkManagementService"},
        {"bluetooth_manager", "android.bluetooth.IBluetoothManager"},
        {"account", "android.accounts.IAccountManager"},
        {"netstats", "android.net.INetworkStatsService"},
        {"netpolicy", "android.net.INetworkPolicyManager"},
        {"telephony.registry", "com.android.internal.telephony.ITelephonyRegistry"},
        {"phone", "com.android.internal.telephony.ITelephony"},
        {"isub", "com.android.internal.telephony.ISub"},
        {"storagestats", "android.app.usage.IStorageStatsManager"},
        {"permission", "android.os.IPermissionController"},
        {"dropbox", "com.android.internal.os.IDropBoxManagerService"},
        {"search", "android.app.ISearchManager"},
        {"restrictions", "android.content.IRestrictionsManager"},
        {"biometric", "android.hardware.biometrics.IAuthService"},
        {"print", "android.print.IPrintManager"},
        {"country_detector", "android.location.ICountryDetector"},
        {"ethernet", "android.net.IEthernetManager"},
        // framework-wifi.jar (Wi-Fi APEX): WifiManager; Wi-Fi is reported as off.
        {"wifi", "android.net.wifi.IWifiManager"},
        // Asked for by Settings pages (Display, Connected devices, Network).
        {"usb", "android.hardware.usb.IUsbManager"},
        {"vrmanager", "android.service.vr.IVrManager"},
        {"dreams", "android.service.dreams.IDreamManager"},
        {"network_score", "android.net.INetworkScoreService"},
        {"media_router", "android.media.IMediaRouterService"},
        {"telecom", "com.android.internal.telecom.ITelecomService"},
        {"slice", "android.app.slice.ISliceManager"},
        {"app_prediction", "android.app.prediction.IPredictionManager"},
    };

    /** System process: register every fake service, plus the control binder, with servicemanager. */
    public static void publish() {
        Map<String, IBinder> cache = sCacheMap();
        int n = 0;
        for (String[] s : SERVICES) {
            IBinder b = cache.get(s[0]);
            if (b == null) continue;
            android.os.ServiceManager.addService(s[0], b);
            n++;
        }
        android.os.ServiceManager.addService(CONTROL, new Control());
        System.err.println("[wkhost] system: published " + n + " services + " + CONTROL);
    }

    /**
     * App process in mode 2: forget the in-process fakes (a process restored from the zygote
     * snapshot has them in ServiceManager.sCache) and wait for the system process.
     */
    public static void useRemote() {
        sRemote = true;
        // BinderProxy.transact calls into AppOpsManager, whose static initializer itself asks
        // for the package service: initialise it while the in-process fakes still answer.
        try {
            Class.forName("android.app.AppOpsManager");
        } catch (ClassNotFoundException ignored) {
        }
        sCacheMap().clear();
        // Framework singletons that cached a service before the snapshot was taken.
        clearStatic("android.app.ActivityThread", "sPackageManager");
        clearStatic("android.app.ActivityThread", "sPermissionManager");
        clearStatic("android.view.WindowManagerGlobal", "sWindowManagerService");
        clearStatic("android.view.WindowManagerGlobal", "sWindowSession");
        clearSingleton("android.app.ActivityManager", "IActivityManagerSingleton");
        clearSingleton("android.app.ActivityTaskManager", "IActivityTaskManagerSingleton");
        long t0 = android.os.SystemClock.uptimeMillis();
        while (android.os.ServiceManager.checkService(CONTROL) == null) {
            if (android.os.SystemClock.uptimeMillis() - t0 > 30000) {
                throw new IllegalStateException("system process did not publish " + CONTROL);
            }
            android.os.SystemClock.sleep(20);
        }
        System.err.println("[wkhost] remote services ready after "
                + (android.os.SystemClock.uptimeMillis() - t0) + " ms");
        wrapActivityTaskManager();
    }

    /**
     * The system process does not see this app's activity stack (it lives here in WkHost),
     * so the questions about it are answered here and everything else goes to the system
     * process: getTaskForActivity(token, onlyRoot) is what Activity.isTaskRoot() asks.
     */
    private static void wrapActivityTaskManager() {
        try {
            Class<?> atm = Class.forName("android.app.ActivityTaskManager");
            final Object real = atm.getMethod("getService").invoke(null);
            Class<?> itf = Class.forName("android.app.IActivityTaskManager");
            Object wrapped = Proxy.newProxyInstance(itf.getClassLoader(), new Class<?>[] { itf },
                    new InvocationHandler() {
                        @Override
                        public Object invoke(Object proxy, Method m, Object[] a) throws Throwable {
                            if ("getTaskForActivity".equals(m.getName()) && a != null && a.length > 1
                                    && Boolean.TRUE.equals(a[1]) && a[0] instanceof IBinder
                                    && !WkHost.isRootToken((IBinder) a[0])) {
                                return Integer.valueOf(-1);
                            }
                            try {
                                return m.invoke(real, a);
                            } catch (java.lang.reflect.InvocationTargetException e) {
                                throw e.getCause();
                            }
                        }
                    });
            Field f = atm.getDeclaredField("IActivityTaskManagerSingleton");
            f.setAccessible(true);
            Object singleton = f.get(null);
            Field inst = Class.forName("android.util.Singleton").getDeclaredField("mInstance");
            inst.setAccessible(true);
            inst.set(singleton, wrapped);
        } catch (Throwable t) {
            System.err.println("[wkhost] warn: cannot wrap IActivityTaskManager: " + t);
        }
    }

    private static void clearStatic(String cls, String field) {
        try {
            Field f = Class.forName(cls).getDeclaredField(field);
            f.setAccessible(true);
            f.set(null, null);
        } catch (Throwable t) {
            System.err.println("[wkhost] warn: cannot reset " + cls + "." + field + ": " + t);
        }
    }

    private static void clearSingleton(String cls, String field) {
        try {
            Field f = Class.forName(cls).getDeclaredField(field);
            f.setAccessible(true);
            Object singleton = f.get(null);
            Field inst = Class.forName("android.util.Singleton").getDeclaredField("mInstance");
            inst.setAccessible(true);
            inst.set(singleton, null);
        } catch (Throwable t) {
            System.err.println("[wkhost] warn: cannot reset " + cls + "." + field + ": " + t);
        }
    }

    @SuppressWarnings("unchecked")
    private static Map<String, IBinder> sCacheMap() {
        try {
            Field cacheField = Class.forName("android.os.ServiceManager").getDeclaredField("sCache");
            cacheField.setAccessible(true);
            Map<String, IBinder> cache = (Map<String, IBinder>) cacheField.get(null);
            if (cache == null) {
                cache = new HashMap<String, IBinder>();
                cacheField.set(null, cache);
            }
            return cache;
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException(e);
        }
    }

    private static void controlCall(int code, android.os.Parcel d, android.os.Parcel r) {
        try {
            IBinder b = android.os.ServiceManager.getService(CONTROL);
            b.transact(code, d, r, 0);
            r.readException();
        } catch (android.os.RemoteException e) {
            throw new IllegalStateException(e);
        }
    }

    /** The system process side of {@link #controlCall}. */
    private static final class Control extends Binder {
        @Override
        protected boolean onTransact(int code, android.os.Parcel d, android.os.Parcel r, int flags)
                throws android.os.RemoteException {
            if (code != CTL_REGISTER_PACKAGE && code != CTL_SET_CONFIG) {
                return super.onTransact(code, d, r, flags);
            }
            d.enforceInterface(CONTROL);
            ClassLoader cl = FakeServices.class.getClassLoader();
            if (code == CTL_REGISTER_PACKAGE) {
                PackageInfo pi = d.readParcelable(cl);
                ApplicationInfo ai = d.readParcelable(cl);
                ActivityInfo act = d.readParcelable(cl);
                registerPackage(pi, ai, act);
                int uid = uidFor(ai.packageName);
                ai.uid = uid;
                System.err.println("[wkhost] system: registered " + ai.packageName + " as uid " + uid
                        + " (caller uid " + Binder.getCallingUid() + " pid " + Binder.getCallingPid() + ")");
                r.writeNoException();
                r.writeInt(uid);
                return true;
            } else {
                setConfig((Configuration) d.readParcelable(cl));
            }
            r.writeNoException();
            return true;
        }
    }

    @SuppressWarnings("unchecked")
    /** Display size and density reported by the fake services from now on. */
    public static void setDisplay(int w, int h, int dpi) {
        sW = w;
        sH = h;
        sDpi = dpi;
    }

    public static void install(int w, int h, int dpi) throws Exception {
        sW = w;
        sH = h;
        sDpi = dpi;

        Class<?> smClass = Class.forName("android.os.ServiceManager");
        Field cacheField = smClass.getDeclaredField("sCache");
        cacheField.setAccessible(true);
        Map<String, IBinder> cache = (Map<String, IBinder>) cacheField.get(null);
        if (cache == null) {
            cache = new HashMap<String, IBinder>();
            cacheField.set(null, cache);
        }

        for (String[] svc : SERVICES) {
            installOne(cache, svc[0], svc[1]);
        }
    }

    private static void installOne(Map<String, IBinder> cache, String serviceName, String ifaceName) {
        try {
            Class<?> iface = Class.forName(ifaceName);
            IBinder b = makeProxyBinder(iface, ifaceName);
            cache.put(serviceName, b);
        } catch (Throwable t) {
            System.err.println("[wkhost] warn: cannot install fake service " + serviceName
                    + " (" + ifaceName + "): " + t);
        }
    }

    private static IBinder makeProxyBinder(final Class<?> iface, final String descriptor) {
        return (IBinder) makeProxy(iface, null, descriptor);
    }

    /**
     * Instantiates the build-time generated {@code com.wkernel.host.gen.S_*} subclass of the
     * real AIDL Stub (see tools/wkhost/gen/GenStubs.java). It is a genuine Binder with a real
     * onTransact, so it answers both in-process calls and binder transactions from other
     * processes, and looks exactly like a system service object to apps.
     */
    private static Object makeProxy(final Class<?> iface, final IBinder unused, final String descriptor) {
        String cls = "com.wkernel.host.gen.S_" + descriptor.replace('.', '_').replace('$', '_');
        try {
            return Class.forName(cls).newInstance();
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException("no generated stub " + cls, e);
        }
    }

    /** Entry point of every generated stub method. */
    public static Object call(Object self, String descriptor, String name, Object[] args, Class<?> rt) {
        String sig = descriptor + "." + name;
        if (LOGGED.add(sig)) {
            int cu = Binder.getCallingUid();
            System.err.println("[wkhost] svc " + sig + (cu == android.os.Process.myUid() ? "" : " (from uid " + cu + ")"));
        }
        try {
            Object handled = dispatchSpecific(descriptor, name, args);
            if (handled != UNHANDLED) {
                return handled == null && rt.isPrimitive() ? defaultReturn(rt) : handled;
            }
        } catch (Exception e) {
            throw FakeServices.<RuntimeException>sneaky(e);
        }
        answerResultReceivers(args);
        return defaultReturn(rt);
    }

    /**
     * An unhandled call that got a com.android.internal.os.IResultReceiver (content capture,
     * autofill, ...) is answered with an empty result: SyncResultReceiver callers otherwise
     * block 5 s and then throw.
     */
    private static void answerResultReceivers(Object[] args) {
        if (args == null) return;
        for (Object a : args) {
            if (a instanceof com.android.internal.os.IResultReceiver) {
                try {
                    ((com.android.internal.os.IResultReceiver) a).send(0, null);
                } catch (Throwable ignored) {
                }
            }
        }
    }

    /** New instance of a class whose no-argument constructor is hidden. */
    private static Object newHidden(String cls) throws Exception {
        java.lang.reflect.Constructor<?> c = Class.forName(cls).getDeclaredConstructor();
        c.setAccessible(true);
        return c.newInstance();
    }

    @SuppressWarnings("unchecked")
    private static <T extends Throwable> T sneaky(Throwable t) throws T {
        throw (T) t;
    }

    private static final Object UNHANDLED = new Object();

    private static Object dispatchSpecific(String desc, String method, Object[] args) throws Exception {
        if ("android.app.INotificationManager".equals(desc)
                && ("getNotificationPolicy".equals(method) || "getConsolidatedNotificationPolicy".equals(method))) {
            return new android.app.NotificationManager.Policy(0, 0, 0); // nothing bypasses DND
        }
        if ("android.app.usage.IStorageStatsManager".equals(desc)) {
            // Empty per-package/uid/user stats (callers dereference them).
            if (method.startsWith("queryStatsFor")) return newHidden("android.app.usage.StorageStats");
            if ("queryExternalStatsForUser".equals(method)) return newHidden("android.app.usage.ExternalStorageStats");
        }
        if ("android.net.wifi.IWifiManager".equals(desc)) {
            // No Wi-Fi hardware: radio off, hotspot off, an empty (disconnected) connection.
            if ("getWifiEnabledState".equals(method)) return Integer.valueOf(1); // WIFI_STATE_DISABLED
            if ("getWifiApEnabledState".equals(method)) return Integer.valueOf(11); // WIFI_AP_STATE_DISABLED
            if ("getConnectionInfo".equals(method)) {
                java.lang.reflect.Constructor<?> c =
                        Class.forName("android.net.wifi.WifiInfo").getDeclaredConstructor();
                c.setAccessible(true);
                return c.newInstance();
            }
            return UNHANDLED;
        }
        if ("android.view.IWindowManager".equals(desc)) {
            if ("openSession".equals(method)) {
                Class<?> wsClass = Class.forName("android.view.IWindowSession");
                return makeProxy(wsClass, new Binder(), "android.view.IWindowSession");
            }
            if ("getCurrentAnimatorScale".equals(method) || "getAnimationScale".equals(method)) {
                return Float.valueOf(1.0f);
            }
            if ("getInitialDisplaySize".equals(method) || "getBaseDisplaySize".equals(method)) {
                setPointArg(args, sW, sH);
                return null;
            }
        } else if ("android.view.IWindowSession".equals(desc)) {
            if (method.startsWith("addToDisplay")) {
                setRectArgs(args, true, false);
                // A window that asked for an input channel gets a real one: across binder the
                // Stub always returns the out-parameter, and an uninitialised channel makes
                // ViewRootImpl's InputEventReceiver throw. We keep the server end.
                for (Object a : args) {
                    if (a instanceof android.view.InputChannel) {
                        android.view.InputChannel[] pair =
                                android.view.InputChannel.openInputChannelPair("wkwindow");
                        pair[1].transferTo((android.view.InputChannel) a);
                        SERVER_CHANNELS.add(pair[0]);
                    }
                }
                return Integer.valueOf(0);
            }
            if ("relayout".equals(method)) {
                setRectArgs(args, false, true);
                setMergedConfigArg(args, getConfig());
                setPointArg(args, sW, sH);
                return Integer.valueOf(0);
            }
            if ("getInTouchMode".equals(method)) {
                return Boolean.TRUE;
            }
        } else if ("android.hardware.display.IDisplayManager".equals(desc)) {
            if ("getDisplayIds".equals(method)) {
                return new int[] { 0 };
            }
            if ("getDisplayInfo".equals(method)) {
                return buildDisplayInfo();
            }
            if ("getStableDisplaySize".equals(method)) {
                return new Point(sW, sH);
            }
        } else if ("android.content.pm.IPackageManager".equals(desc)
                || "android.permission.IPermissionManager".equals(desc)) {
            if ("getPackageInfo".equals(method) && args != null && args.length > 0
                    && args[0] instanceof String) {
                PackageInfo pi = findPi((String) args[0]);
                long flags = args.length > 1 && args[1] instanceof Number ? ((Number) args[1]).longValue() : 0;
                if (pi != null && (flags & (PackageManager.GET_SIGNATURES
                        | PackageManager.GET_SIGNING_CERTIFICATES)) != 0) {
                    addSignatures(pi);
                }
                return pi;
            }
            if ("getApplicationInfo".equals(method) && args != null && args.length > 0
                    && args[0] instanceof String) {
                PackageInfo pi = findPi((String) args[0]);
                return pi == null ? null : pi.applicationInfo;
            }
            if ("getActivityInfo".equals(method) && args != null && args.length > 0) {
                if (args[0] instanceof ComponentName) {
                    ComponentName cn = (ComponentName) args[0];
                    PackageInfo pi = findPi(cn.getPackageName());
                    ActivityInfo a = findActivity(pi, cn.getClassName());
                    if (a != null) {
                        return a;
                    }
                    if (pi != null && pi == sPackageInfo) {
                        return sDefaultActivity;
                    }
                }
                return null;
            }
            if ("checkPermission".equals(method) || "checkUidPermission".equals(method)) {
                return Integer.valueOf(0);
            }
            if ("hasSystemFeature".equals(method)) {
                return Boolean.FALSE;
            }
            if ("getInstalledPackages".equals(method)) {
                List<PackageInfo> all = new ArrayList<PackageInfo>();
                for (Pkg k : allPkgs()) all.add(k.pi);
                return makeParceledListSlice(all);
            }
            if ("getInstalledApplications".equals(method)) {
                List<ApplicationInfo> all = new ArrayList<ApplicationInfo>();
                for (Pkg k : allPkgs()) all.add(k.pi.applicationInfo);
                return makeParceledListSlice(all);
            }
            if ("queryIntentActivities".equals(method)) {
                List<ResolveInfo> out = new ArrayList<ResolveInfo>();
                android.content.Intent intent = (args != null && args.length > 0
                        && args[0] instanceof android.content.Intent) ? (android.content.Intent) args[0] : null;
                if (intent != null && intent.getComponent() != null) {
                    ComponentName cn = intent.getComponent();
                    ActivityInfo a = findActivity(findPi(cn.getPackageName()), cn.getClassName());
                    if (a != null) out.add(resolveInfo(a));
                } else if (intent != null && intent.getCategories() != null
                        && (intent.hasCategory(android.content.Intent.CATEGORY_LAUNCHER)
                            || intent.hasCategory(android.content.Intent.CATEGORY_HOME))) {
                    boolean home = intent.hasCategory(android.content.Intent.CATEGORY_HOME);
                    for (Pkg k : allPkgs()) {
                        if (intent.getPackage() != null && !intent.getPackage().equals(k.pi.packageName)) {
                            continue;
                        }
                        ActivityInfo a = findActivity(k.pi, home ? k.home : k.launcher);
                        if (a != null) out.add(resolveInfo(a));
                    }
                } else if (sDefaultActivity != null) {
                    out.add(resolveInfo(sDefaultActivity));
                }
                return makeParceledListSlice(out);
            }
            if ("getPackageUid".equals(method) && args != null && args.length > 0
                    && args[0] instanceof String) {
                String pkgName = (String) args[0];
                if ("android".equals(pkgName) || "system".equals(pkgName)) {
                    return Integer.valueOf(1000);
                }
                PackageInfo pi = findPi(pkgName);
                if (pi == null) return Integer.valueOf(-1);
                int uid = pi.applicationInfo != null ? pi.applicationInfo.uid : 0;
                return Integer.valueOf(uid > 0 ? uid : FIRST_APPLICATION_UID);
            }
            if ("getPackagesForUid".equals(method) && args != null && args.length > 0) {
                int uid = ((Integer) args[0]).intValue();
                List<String> names = new ArrayList<String>();
                for (Pkg k : allPkgs()) {
                    if (k.pi.applicationInfo.uid == uid) names.add(k.pi.packageName);
                }
                if (names.isEmpty() && sAppInfo != null) names.add(sAppInfo.packageName);
                return names.toArray(new String[0]);
            }
            if ("getSystemSharedLibraryNames".equals(method)) {
                return new String[0];
            }
            if ("resolveContentProvider".equals(method) && args != null && args.length > 0 && args[0] instanceof String) {
                String auth = (String) args[0];
                for (Pkg k : allPkgs()) {
                    if (k.pi.providers == null) continue;
                    for (ProviderInfo pInfo : k.pi.providers) {
                        if (pInfo != null && pInfo.authority != null) {
                            for (String part : pInfo.authority.split(";")) {
                                if (auth.equals(part)) {
                                    return pInfo;
                                }
                            }
                        }
                    }
                }
                return null;
            }
            if ("getServiceInfo".equals(method) && args != null && args.length > 0 && args[0] instanceof ComponentName) {
                ComponentName cn = (ComponentName) args[0];
                PackageInfo pi = findPi(cn.getPackageName());
                if (pi != null && pi.services != null) {
                    for (ServiceInfo sInfo : pi.services) {
                        if (sInfo != null && cn.getClassName().equals(sInfo.name)) {
                            return sInfo;
                        }
                    }
                }
                return null;
            }
            if ("getProviderInfo".equals(method) && args != null && args.length > 0 && args[0] instanceof ComponentName) {
                ComponentName cn = (ComponentName) args[0];
                PackageInfo pi = findPi(cn.getPackageName());
                if (pi != null && pi.providers != null) {
                    for (ProviderInfo pInfo : pi.providers) {
                        if (pInfo != null && cn.getClassName().equals(pInfo.name)) {
                            if (pInfo.applicationInfo == null) {
                                pInfo.applicationInfo = pi.applicationInfo;
                            }
                            return pInfo;
                        }
                    }
                }
                return null;
            }
        } else if ("android.app.IActivityManager".equals(desc)
                || "android.app.IActivityTaskManager".equals(desc)) {
            if ("getConfiguration".equals(method)) {
                return getConfig();
            }
            if ("finishActivity".equals(method)) {
                // Activity.finish() only marks itself finishing when this says yes.
                return Boolean.TRUE;
            }
            if ("getTaskForActivity".equals(method)) {
                // Activity.isTaskRoot(): only the bottom of the app's activity stack is root.
                boolean onlyRoot = args != null && args.length > 1 && Boolean.TRUE.equals(args[1]);
                if (onlyRoot && args[0] instanceof IBinder && !WkHost.isRootToken((IBinder) args[0])) {
                    return Integer.valueOf(-1);
                }
                return Integer.valueOf(1);
            }
            if ("onBackPressedOnTaskRoot".equals(method)) {
                // BACK on the root activity: Android would move the task behind; here the app
                // finishes (its process then exits and the screen goes back to the home app).
                if (args != null && args.length > 1 && args[1] != null) {
                    try {
                        Method m = args[1].getClass().getMethod("requestFinish");
                        m.setAccessible(true);
                        m.invoke(args[1]);
                    } catch (Throwable t) {
                        System.err.println("[wkhost] warn requestFinish: " + t);
                    }
                }
                return null;
            }
            if ("checkPermission".equals(method)) {
                return Integer.valueOf(0);
            }
            if (method.startsWith("registerReceiver") && args != null) {
                // Sticky broadcasts the system always has: the battery state.
                for (Object a : args) {
                    if (a instanceof android.content.IntentFilter
                            && ((android.content.IntentFilter) a).hasAction(
                                    android.content.Intent.ACTION_BATTERY_CHANGED)) {
                        return batteryIntent();
                    }
                }
                return null;
            }
            if (sSystem && method.startsWith("startActivity") && args != null) {
                for (Object a : args) {
                    if (a instanceof android.content.Intent) {
                        return Integer.valueOf(startApp((android.content.Intent) a));
                    }
                }
            }
            if ("getContentProvider".equals(method) || "getContentProviderExternal".equals(method)) {
                String auth = "settings";
                if (args != null) {
                    for (Object a : args) {
                        if (a instanceof String) {
                            auth = (String) a;
                            break;
                        }
                    }
                }
                return buildContentProviderHolder(auth);
            }
        } else if ("android.content.pm.ILauncherApps".equals(desc)) {
            if ("getLauncherActivities".equals(method)) {
                String only = args != null && args.length > 1 ? (String) args[1] : null;
                List<ResolveInfo> out = new ArrayList<ResolveInfo>();
                for (Pkg k : allPkgs()) {
                    if (only != null && !only.equals(k.pi.packageName)) continue;
                    ActivityInfo a = findActivity(k.pi, k.launcher);
                    if (a != null) out.add(resolveInfo(a));
                }
                System.err.println("[wkhost] launcher activities"
                        + (only == null ? "" : " of " + only) + ": " + out.size());
                return makeParceledListSlice(out);
            }
            if ("resolveActivity".equals(method) && args != null && args[1] instanceof ComponentName) {
                ComponentName cn = (ComponentName) args[1];
                return findActivity(findPi(cn.getPackageName()), cn.getClassName());
            }
            if ("getApplicationInfo".equals(method) && args != null && args[1] instanceof String) {
                PackageInfo pi = findPi((String) args[1]);
                return pi == null ? null : pi.applicationInfo;
            }
            if ("isPackageEnabled".equals(method)) {
                return Boolean.valueOf(args != null && findPi((String) args[1]) != null);
            }
            if ("isActivityEnabled".equals(method)) {
                return Boolean.TRUE;
            }
            if ("startActivityAsUser".equals(method) && args != null && args[3] instanceof ComponentName) {
                android.content.Intent i = new android.content.Intent(android.content.Intent.ACTION_MAIN)
                        .addCategory(android.content.Intent.CATEGORY_LAUNCHER)
                        .setComponent((ComponentName) args[3]);
                if (sSystem) startApp(i);
                return null;
            }
        } else if ("com.android.internal.app.IBatteryStats".equals(desc)
                && "getStatisticsStream".equals(method)) {
            // Without a stream BatteryStatsHelper falls back to a bare BatteryStatsImpl()
            // with no timers, and Settings' battery page crashes: send an empty history.
            try {
                if (sBatteryStats == null) {
                    com.android.internal.os.BatteryStatsImpl st = new com.android.internal.os.BatteryStatsImpl(
                            null, new android.os.Handler(android.os.Looper.getMainLooper()), null, null, null);
                    android.os.Parcel out = android.os.Parcel.obtain();
                    try {
                        st.writeToParcel(out, 0);
                        sBatteryStats = out.marshall();
                    } finally {
                        out.recycle();
                    }
                }
                return android.os.ParcelFileDescriptor.fromData(sBatteryStats, "battery-stats");
            } catch (Throwable t) {
                System.err.println("[wkhost] warn battery stats: " + t);
                return null;
            }
        } else if ("android.os.IUserManager".equals(desc)) {
            // One user (0), the owner, with no other profiles.
            if ("getProfiles".equals(method) || "getUsers".equals(method)) {
                return Collections.singletonList(ownerUser());
            }
            if ("getUserInfo".equals(method) || "getPrimaryUser".equals(method)
                    || "getProfileParent".equals(method)) {
                return "getProfileParent".equals(method) ? null : ownerUser();
            }
            if ("getProfileIds".equals(method)) {
                return new int[] { 0 };
            }
            if ("getProfileParentId".equals(method)) {
                return Integer.valueOf(0);
            }
            if ("getUserHandle".equals(method) || "getUserSerialNumber".equals(method)) {
                return Integer.valueOf(0);
            }
            if ("isUserUnlocked".equals(method) || "isUserRunning".equals(method)
                    || "isSameProfileGroup".equals(method) || "isUserUnlockingOrUnlocked".equals(method)) {
                return Boolean.TRUE;
            }
        } else if ("android.hardware.input.IInputManager".equals(desc)) {
            if ("getInputDeviceIds".equals(method)) {
                return new int[] { -1, 0 };
            }
            if ("getInputDevice".equals(method)) {
                int devId = (args != null && args.length > 0 && args[0] instanceof Integer)
                        ? ((Integer) args[0]).intValue()
                        : -1;
                if (devId == -1 || devId == 0) {
                    return createFakeInputDevice(devId);
                }
                return null;
            }
        } else if ("android.content.IContentProvider".equals(desc)) {
            if ("call".equals(method)) {
                Bundle b = new Bundle();
                if (args != null) {
                    for (Object a : args) {
                        if (a instanceof String && ((String) a).startsWith("LIST_")) {
                            b.putSerializable("value", new HashMap<String, String>());
                            break;
                        }
                    }
                }
                return b;
            }
        } else if ("android.os.storage.IStorageManager".equals(desc)) {
            if ("getVolumeList".equals(method)) {
                android.os.storage.StorageVolume sv = createPrimaryStorageVolume();
                if (sv != null) {
                    return new android.os.storage.StorageVolume[] { sv };
                }
            }
            if ("getVolumeState".equals(method)) {
                return android.os.Environment.MEDIA_MOUNTED;
            }
        }
        return UNHANDLED;
    }

    private static android.os.storage.StorageVolume sPrimaryStorageVolume;

    private static android.os.storage.StorageVolume createPrimaryStorageVolume() {
        if (sPrimaryStorageVolume != null) return sPrimaryStorageVolume;
        try {
            java.io.File dir = new java.io.File("/storage/emulated/0");
            dir.mkdirs();
            for (java.lang.reflect.Constructor<?> c :
                    android.os.storage.StorageVolume.class.getDeclaredConstructors()) {
                Class<?>[] pt = c.getParameterTypes();
                if (pt.length < 10) continue;
                Object[] init = new Object[pt.length];
                int strIdx = 0;
                int boolIdx = 0;
                for (int i = 0; i < pt.length; i++) {
                    Class<?> t = pt[i];
                    if (t == java.io.File.class) {
                        init[i] = dir;
                    } else if (t == String.class) {
                        if (strIdx == 0) init[i] = "emulated;0";
                        else if (strIdx == 1) init[i] = "Internal shared storage";
                        else if (i == pt.length - 1) init[i] = android.os.Environment.MEDIA_MOUNTED;
                        else init[i] = null;
                        strIdx++;
                    } else if (t == boolean.class) {
                        // primary=true, removable=false, emulated=true, ...
                        init[i] = (boolIdx == 0 || boolIdx == 2);
                        boolIdx++;
                    } else if (t == long.class) {
                        init[i] = Long.valueOf(0L);
                    } else if (t == int.class) {
                        init[i] = Integer.valueOf(0);
                    } else if (t == android.os.UserHandle.class) {
                        init[i] = android.os.Process.myUserHandle();
                    } else {
                        init[i] = null;
                    }
                }
                c.setAccessible(true);
                sPrimaryStorageVolume = (android.os.storage.StorageVolume) c.newInstance(init);
                return sPrimaryStorageVolume;
            }
        } catch (Throwable t) {
            System.err.println("[wkhost] warn createPrimaryStorageVolume: " + t);
        }
        return null;
    }

    private static android.view.InputDevice createFakeInputDevice(int id) {
        android.os.Parcel p = android.os.Parcel.obtain();
        android.view.KeyCharacterMap kcm = null;
        try {
            p.writeInt(android.view.KeyCharacterMap.SPECIAL_FUNCTION);
            p.writeInt(0);
            p.setDataPosition(0);
            kcm = android.view.KeyCharacterMap.CREATOR.createFromParcel(p);
        } catch (Throwable t) {
            android.util.Log.w("wkhost", "createKcm failed: " + t);
        } finally {
            p.recycle();
        }
        try {
            java.lang.reflect.Constructor<android.view.InputDevice> ctor =
                    android.view.InputDevice.class.getDeclaredConstructor(
                            int.class, int.class, int.class, String.class,
                            int.class, int.class, String.class, boolean.class,
                            int.class, int.class, android.view.KeyCharacterMap.class,
                            boolean.class, boolean.class, boolean.class);
            ctor.setAccessible(true);
            return ctor.newInstance(
                    id, 1, -1,
                    id == -1 ? "Virtual" : "wkernel-touch",
                    0, 0,
                    id == -1 ? "virtual" : "wkernel-input-" + id,
                    false,
                    android.view.InputDevice.SOURCE_TOUCHSCREEN | android.view.InputDevice.SOURCE_KEYBOARD,
                    android.view.InputDevice.KEYBOARD_TYPE_NONE,
                    kcm, false, false, false);
        } catch (Throwable t) {
            android.util.Log.w("wkhost", "createFakeInputDevice failed: " + t);
            return null;
        }
    }

    private static Object buildContentProviderHolder(String authority) throws Exception {
        ProviderInfo pinfo = new ProviderInfo();
        pinfo.authority = authority;
        pinfo.packageName = "com.android.providers.settings";
        pinfo.name = "com.android.providers.settings.SettingsProvider";
        pinfo.processName = "system";
        ApplicationInfo pai = new ApplicationInfo();
        pai.packageName = "com.android.providers.settings";
        pai.uid = 1000;
        pinfo.applicationInfo = pai;
        Class<?> cphCls = Class.forName("android.app.ContentProviderHolder");
        Constructor<?> ctor = cphCls.getConstructor(ProviderInfo.class);
        Object holder = ctor.newInstance(pinfo);
        Class<?> icpCls = Class.forName("android.content.IContentProvider");
        Object icpProxy = makeProxy(icpCls, new Binder(), "android.content.IContentProvider");
        setField(holder, "provider", icpProxy);
        setField(holder, "noReleaseNeeded", Boolean.TRUE);
        return holder;
    }

    private static void setPointArg(Object[] args, int w, int h) {
        if (args == null) return;
        for (Object a : args) {
            if (a instanceof Point) {
                ((Point) a).set(w, h);
            }
        }
    }

    private static void setRectArgs(Object[] args, boolean firstOnly, boolean firstAndFifth) {
        if (args == null) return;
        int idx = 0;
        for (Object a : args) {
            if (a instanceof Rect) {
                if ((firstOnly && idx == 0) || (firstAndFifth && (idx == 0 || idx == 4))) {
                    ((Rect) a).set(0, 0, sW, sH);
                }
                idx++;
            }
        }
    }

    private static void setMergedConfigArg(Object[] args, Configuration cfg) {
        if (args == null || cfg == null) return;
        for (Object a : args) {
            if (a != null && "android.util.MergedConfiguration".equals(a.getClass().getName())) {
                try {
                    Method m = a.getClass().getMethod("setConfiguration", Configuration.class, Configuration.class);
                    m.invoke(a, cfg, cfg);
                } catch (Throwable ignored) {}
            }
        }
    }

    private static Object buildDisplayInfo() throws Exception {
        Class<?> diClass = Class.forName("android.view.DisplayInfo");
        Object di = diClass.getConstructor().newInstance();
        setField(di, "type", 1);
        setField(di, "name", "wkernel");
        setField(di, "uniqueId", "local:0");
        setField(di, "appWidth", sW);
        setField(di, "appHeight", sH);
        setField(di, "logicalWidth", sW);
        setField(di, "logicalHeight", sH);
        setField(di, "largestNominalAppWidth", sW);
        setField(di, "largestNominalAppHeight", sH);
        setField(di, "smallestNominalAppWidth", sW);
        setField(di, "smallestNominalAppHeight", sH);
        setField(di, "logicalDensityDpi", sDpi);
        setField(di, "physicalXDpi", (float) sDpi);
        setField(di, "physicalYDpi", (float) sDpi);
        setField(di, "modeId", 1);
        setField(di, "defaultModeId", 1);
        setField(di, "supportedColorModes", new int[] { 0 });
        setField(di, "state", 2); // Display.STATE_ON
        setField(di, "presentationDeadlineNanos", 16666666L);

        try {
            Class<?> modeCls = Class.forName("android.view.Display$Mode");
            Constructor<?> mc = modeCls.getDeclaredConstructor(int.class, int.class, int.class, float.class);
            mc.setAccessible(true);
            Object mode = mc.newInstance(1, sW, sH, 60.0f);
            Object modes = Array.newInstance(modeCls, 1);
            Array.set(modes, 0, mode);
            setField(di, "supportedModes", modes);
        } catch (Throwable ignored) {}

        return di;
    }

    private static void setField(Object target, String name, Object value) {
        try {
            Field f = target.getClass().getField(name);
            f.setAccessible(true);
            f.set(target, value);
        } catch (Throwable ignored) {
            try {
                Field f = target.getClass().getDeclaredField(name);
                f.setAccessible(true);
                f.set(target, value);
            } catch (Throwable ignored2) {}
        }
    }

    private static Object emptyParceledListSlice() {
        return makeParceledListSlice(Collections.emptyList());
    }

    private static Object makeParceledListSlice(List<?> items) {
        try {
            Class<?> cls = Class.forName("android.content.pm.ParceledListSlice");
            if (items == null || items.isEmpty()) {
                try {
                    return cls.getMethod("emptyList").invoke(null);
                } catch (Throwable ignored) {}
            }
            Constructor<?> ctor = cls.getConstructor(List.class);
            return ctor.newInstance(items != null ? items : Collections.emptyList());
        } catch (Throwable t) {
            return null;
        }
    }

    private static Object defaultReturn(Class<?> rt) {
        if (rt == Void.TYPE) return null;
        if (rt == Boolean.TYPE || rt == Boolean.class) return Boolean.FALSE;
        if (rt == Byte.TYPE || rt == Byte.class) return Byte.valueOf((byte) 0);
        if (rt == Short.TYPE || rt == Short.class) return Short.valueOf((short) 0);
        if (rt == Integer.TYPE || rt == Integer.class) return Integer.valueOf(0);
        if (rt == Long.TYPE || rt == Long.class) return Long.valueOf(0L);
        if (rt == Float.TYPE || rt == Float.class) return Float.valueOf(0.0f);
        if (rt == Double.TYPE || rt == Double.class) return Double.valueOf(0.0d);
        if (rt == Character.TYPE || rt == Character.class) return Character.valueOf('\0');
        if (rt.isArray()) return Array.newInstance(rt.getComponentType(), 0);
        if (List.class.isAssignableFrom(rt)) return Collections.emptyList();
        if (Map.class.isAssignableFrom(rt)) return Collections.emptyMap();
        if (Bundle.class.isAssignableFrom(rt)) return new Bundle();
        if ("android.content.pm.ParceledListSlice".equals(rt.getName())) {
            return emptyParceledListSlice();
        }
        return null;
    }
}
