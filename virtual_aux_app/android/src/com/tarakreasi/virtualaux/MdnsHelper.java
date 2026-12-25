package com.tarakreasi.virtualaux;

import android.content.Context;
import android.net.nsd.NsdManager;
import android.net.nsd.NsdServiceInfo;
import java.net.Inet4Address;
import java.net.InetAddress;
import java.util.ArrayDeque;
import java.util.LinkedHashMap;
import java.util.Map;

public final class MdnsHelper {
    public static final class ReceiverEndpoint {
        public final String name;
        public final String host;
        public final int ctrlPort;
        public final int rtpPort;
        public final boolean busy;

        public ReceiverEndpoint(String name, String host, int ctrlPort, int rtpPort, boolean busy) {
            this.name = name;
            this.host = host;
            this.ctrlPort = ctrlPort;
            this.rtpPort = rtpPort;
            this.busy = busy;
        }
    }

    public interface DiscoveryListener {
        void onReceiversUpdated(Map<String, ReceiverEndpoint> receivers);
    }

    private final NsdManager nsdManager;
    private NsdManager.DiscoveryListener discoveryListener;
    private NsdManager.RegistrationListener registrationListener;
    private final Map<String, ReceiverEndpoint> discovered = new LinkedHashMap<>();
    // Android NsdManager forbids concurrent resolveService() calls on API <= 33 (FAILURE_ALREADY_ACTIVE);
    // serialize all resolves through a FIFO queue so multi-receiver LANs resolve every unit reliably.
    private final ArrayDeque<NsdServiceInfo> resolveQueue = new ArrayDeque<>();
    private boolean resolving = false;
    private DiscoveryListener activeCb;

    public MdnsHelper(Context ctx) {
        this.nsdManager = (NsdManager) ctx.getSystemService(Context.NSD_SERVICE);
    }

    private synchronized void enqueueResolve(NsdServiceInfo serviceInfo) {
        resolveQueue.addLast(serviceInfo);
        if (!resolving) {
            resolveNextLocked();
        }
    }

    private void resolveNextLocked() {
        if (nsdManager == null || activeCb == null) {
            resolving = false;
            resolveQueue.clear();
            return;
        }
        NsdServiceInfo next = resolveQueue.pollFirst();
        if (next == null) {
            resolving = false;
            return;
        }
        resolving = true;
        final DiscoveryListener cbRef = activeCb;
        try {
            nsdManager.resolveService(next, new NsdManager.ResolveListener() {
                @Override
                public void onResolveFailed(NsdServiceInfo si, int errorCode) {
                    synchronized (MdnsHelper.this) {
                        resolveNextLocked();
                    }
                }

                @Override
                public void onServiceResolved(NsdServiceInfo si) {
                    try {
                        InetAddress addr = si.getHost();
                        if (addr instanceof Inet4Address &&
                                !addr.isLoopbackAddress() &&
                                !addr.isMulticastAddress() &&
                                !addr.isAnyLocalAddress()) {
                            String host = addr.getHostAddress();
                            if (host != null && !host.contains(":")) {
                                Map<String, byte[]> attrs = si.getAttributes();
                                String kind = readAttr(attrs, "kind", "receiver");
                                int ctrl = parseIntAttr(attrs, "ctrl", VirtualAuxProtocol.DEFAULT_CTRL_PORT);
                                int rtp = si.getPort() > 0 ? si.getPort() : VirtualAuxProtocol.DEFAULT_RTP_PORT;
                                if ("receiver".equals(kind) && ctrl >= 1024 && rtp >= 1024) {
                                    String name = readAttr(attrs, "name", si.getServiceName());
                                    boolean busy = "1".equals(readAttr(attrs, "busy", "0"));
                                    synchronized (MdnsHelper.this) {
                                        discovered.put(host, new ReceiverEndpoint(name, host, ctrl, rtp, busy));
                                        cbRef.onReceiversUpdated(new LinkedHashMap<>(discovered));
                                    }
                                }
                            }
                        }
                    } finally {
                        synchronized (MdnsHelper.this) {
                            resolveNextLocked();
                        }
                    }
                }
            });
        } catch (Exception e) {
            resolving = false;
        }
    }

    public synchronized void startDiscovery(DiscoveryListener cb) {
        stopDiscovery();
        if (nsdManager == null) return;
        discovered.clear();
        resolveQueue.clear();
        resolving = false;
        activeCb = cb;
        discoveryListener = new NsdManager.DiscoveryListener() {
            @Override public void onStartDiscoveryFailed(String serviceType, int errorCode) {}
            @Override public void onStopDiscoveryFailed(String serviceType, int errorCode) {}
            @Override public void onDiscoveryStarted(String regType) {}
            @Override public void onDiscoveryStopped(String serviceType) {}

            @Override
            public void onServiceFound(NsdServiceInfo serviceInfo) {
                enqueueResolve(serviceInfo);
            }

            @Override
            public void onServiceLost(NsdServiceInfo serviceInfo) {
                synchronized (MdnsHelper.this) {
                    discovered.values().removeIf(r -> r.name.equals(serviceInfo.getServiceName()));
                    if (activeCb != null) {
                        activeCb.onReceiversUpdated(new LinkedHashMap<>(discovered));
                    }
                }
            }
        };
        nsdManager.discoverServices(VirtualAuxProtocol.MDNS_SERVICE_TYPE, NsdManager.PROTOCOL_DNS_SD, discoveryListener);
    }

    public synchronized void stopDiscovery() {
        activeCb = null;
        resolveQueue.clear();
        resolving = false;
        if (nsdManager != null && discoveryListener != null) {
            try { nsdManager.stopServiceDiscovery(discoveryListener); } catch (Exception ignored) {}
            discoveryListener = null;
        }
    }

    public synchronized void registerReceiver(String name, int channels, int ctrlPort, int rtpPort, boolean busy) {
        unregisterReceiver();
        if (nsdManager == null) return;
        NsdServiceInfo info = new NsdServiceInfo();
        info.setServiceName(name);
        info.setServiceType(VirtualAuxProtocol.MDNS_SERVICE_TYPE);
        info.setPort(rtpPort);
        info.setAttribute("ver", "1");
        info.setAttribute("name", name);
        info.setAttribute("kind", "receiver");
        info.setAttribute("platform", "android");
        info.setAttribute("codec", "opus");
        info.setAttribute("rate", "48000");
        info.setAttribute("ch", String.valueOf(channels));
        info.setAttribute("ctrl", String.valueOf(ctrlPort));
        info.setAttribute("rtp", String.valueOf(rtpPort));
        info.setAttribute("busy", busy ? "1" : "0");

        registrationListener = new NsdManager.RegistrationListener() {
            @Override public void onServiceRegistered(NsdServiceInfo nsdServiceInfo) {}
            @Override public void onRegistrationFailed(NsdServiceInfo serviceInfo, int errorCode) {}
            @Override public void onServiceUnregistered(NsdServiceInfo arg0) {}
            @Override public void onUnregistrationFailed(NsdServiceInfo serviceInfo, int errorCode) {}
        };
        nsdManager.registerService(info, NsdManager.PROTOCOL_DNS_SD, registrationListener);
    }

    public synchronized void unregisterReceiver() {
        if (nsdManager != null && registrationListener != null) {
            try { nsdManager.unregisterService(registrationListener); } catch (Exception ignored) {}
            registrationListener = null;
        }
    }

    private static String readAttr(Map<String, byte[]> attrs, String key, String def) {
        if (attrs == null) return def;
        byte[] v = attrs.get(key);
        return v == null ? def : new String(v);
    }

    private static int parseIntAttr(Map<String, byte[]> attrs, String key, int def) {
        try { return Integer.parseInt(readAttr(attrs, key, String.valueOf(def))); }
        catch (Exception e) { return def; }
    }
}
