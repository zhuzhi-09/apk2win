package com.wkernel.host;

import android.content.ComponentName;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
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
import java.lang.reflect.Method;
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

        installOne(cache, "window", "android.view.IWindowManager");
        installOne(cache, "display", "android.hardware.display.IDisplayManager");
        installOne(cache, "package", "android.content.pm.IPackageManager");
        installOne(cache, "permissionmgr", "android.permission.IPermissionManager");
        installOne(cache, "appops", "com.android.internal.app.IAppOpsService");
        installOne(cache, "user", "android.os.IUserManager");
        installOne(cache, "activity", "android.app.IActivityManager");
        installOne(cache, "activity_task", "android.app.IActivityTaskManager");
        installOne(cache, "input_method", "com.android.internal.view.IInputMethodManager");
        installOne(cache, "input", "android.hardware.input.IInputManager");
        installOne(cache, "uimode", "android.app.IUiModeManager");
        installOne(cache, "power", "android.os.IPowerManager");
        installOne(cache, "accessibility", "android.view.accessibility.IAccessibilityManager");
        installOne(cache, "connectivity", "android.net.IConnectivityManager");
        installOne(cache, "audio", "android.media.IAudioService");
        installOne(cache, "clipboard", "android.content.IClipboard");
        installOne(cache, "notification", "android.app.INotificationManager");
        installOne(cache, "autofill", "android.view.autofill.IAutoFillManager");
        installOne(cache, "content_capture", "android.view.contentcapture.IContentCaptureManager");
        installOne(cache, "statusbar", "com.android.internal.statusbar.IStatusBarService");
        installOne(cache, "graphicsstats", "android.view.IGraphicsStats");
        installOne(cache, "textservices", "com.android.internal.textservice.ITextServicesManager");
        installOne(cache, "uri_grants", "android.app.IUriGrantsManager");
        installOne(cache, "vibrator", "android.os.IVibratorService");
        installOne(cache, "overlay", "android.content.om.IOverlayManager");
        installOne(cache, "mount", "android.os.storage.IStorageManager");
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
        return defaultReturn(rt);
    }

    @SuppressWarnings("unchecked")
    private static <T extends Throwable> T sneaky(Throwable t) throws T {
        throw (T) t;
    }

    private static final Object UNHANDLED = new Object();

    private static Object dispatchSpecific(String desc, String method, Object[] args) throws Exception {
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
            if ("getPackageInfo".equals(method) && args != null && args.length > 0) {
                PackageInfo pi = sPackageInfo;
                if (pi != null && pi.packageName != null && pi.packageName.equals(args[0])) {
                    return pi;
                }
                return null;
            }
            if ("getApplicationInfo".equals(method) && args != null && args.length > 0) {
                ApplicationInfo ai = sAppInfo;
                if (ai != null && ai.packageName != null && ai.packageName.equals(args[0])) {
                    return ai;
                }
                return null;
            }
            if ("getActivityInfo".equals(method) && args != null && args.length > 0) {
                if (args[0] instanceof ComponentName) {
                    ComponentName cn = (ComponentName) args[0];
                    PackageInfo pi = sPackageInfo;
                    if (pi != null && pi.activities != null) {
                        for (ActivityInfo a : pi.activities) {
                            if (cn.getClassName().equals(a.name)) {
                                return a;
                            }
                        }
                    }
                    if (pi != null && pi.packageName != null && pi.packageName.equals(cn.getPackageName())) {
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
                return sPackageInfo != null
                        ? makeParceledListSlice(Collections.singletonList(sPackageInfo))
                        : emptyParceledListSlice();
            }
            if ("getInstalledApplications".equals(method)) {
                return sAppInfo != null
                        ? makeParceledListSlice(Collections.singletonList(sAppInfo))
                        : emptyParceledListSlice();
            }
            if ("queryIntentActivities".equals(method)) {
                if (sDefaultActivity != null) {
                    ResolveInfo ri = new ResolveInfo();
                    ri.activityInfo = sDefaultActivity;
                    return makeParceledListSlice(Collections.singletonList(ri));
                }
                return emptyParceledListSlice();
            }
            if ("getPackageUid".equals(method) && args != null && args.length > 0) {
                ApplicationInfo ai = sAppInfo;
                if (ai != null && ai.packageName != null && ai.packageName.equals(args[0])) {
                    return Integer.valueOf(ai.uid);
                }
                return Integer.valueOf(-1);
            }
            if ("getPackagesForUid".equals(method)) {
                ApplicationInfo ai = sAppInfo;
                if (ai != null && ai.packageName != null) {
                    return new String[] { ai.packageName };
                }
                return new String[0];
            }
            if ("getSystemSharedLibraryNames".equals(method)) {
                return new String[0];
            }
            if ("resolveContentProvider".equals(method) && args != null && args.length > 0 && args[0] instanceof String) {
                String auth = (String) args[0];
                PackageInfo pi = sPackageInfo;
                if (pi != null && pi.providers != null) {
                    for (ProviderInfo pInfo : pi.providers) {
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
                PackageInfo pi = sPackageInfo;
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
                PackageInfo pi = sPackageInfo;
                if (pi != null && pi.providers != null) {
                    for (ProviderInfo pInfo : pi.providers) {
                        if (pInfo != null && cn.getClassName().equals(pInfo.name)) {
                            if (pInfo.applicationInfo == null) {
                                pInfo.applicationInfo = sAppInfo;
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
            if ("checkPermission".equals(method)) {
                return Integer.valueOf(0);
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
        }
        return UNHANDLED;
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
