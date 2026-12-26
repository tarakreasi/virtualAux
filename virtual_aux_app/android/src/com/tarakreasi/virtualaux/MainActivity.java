package com.tarakreasi.virtualaux;

import android.Manifest;
import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.Typeface;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.widget.SeekBar;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

public class MainActivity extends Activity {
    private RadioGroup rgMode;
    private RadioGroup rgChannels;
    private RadioButton rbSender;
    private RadioButton rbReceiver;
    private RadioButton rbStereo;
    private RadioButton rbMono;
    private LinearLayout panelTarget;
    private EditText etTargetIp;
    private Button btnScan;
    private TextView tvScanHint;
    private LinearLayout llReceiverList;
    private TextView tvStatus;
    private TextView tvVolumeLabel;
    private TextView tvDbLevel;
    private ProgressBar pbVuMeter;
    private SeekBar sbVolume;
    private Button btnVolDown;
    private Button btnVolUp;
    private Button btnMute;
    private Button btnToggle;
    private View vStatusLed;
    private TextView tvBadgeText;

    private MdnsHelper mdnsHelper;
    private boolean active = false;
    private boolean muted = false;
    private final Handler uiHandler = new Handler(Looper.getMainLooper());
    private Runnable pendingVolPush;

    private final BroadcastReceiver statusRx = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            String st = intent.getStringExtra("status");
            if (st != null) {
                applyStatusUi(st);
            }
        }
    };

    private final BroadcastReceiver meterRx = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            double db = intent.getDoubleExtra(VirtualAuxService.EXTRA_LEVEL_DB, -90.0);
            updateMeterUi(db);
        }
    };

    private void updateMeterUi(double db) {
        if (db <= -70.0) {
            tvDbLevel.setText("-inf dB");
            pbVuMeter.setProgress(0);
            return;
        }
        tvDbLevel.setText(String.format(Locale.US, "%5.1f dB", db));
        int pct = (int) Math.round(Math.max(0.0, Math.min(100.0, ((db + 60.0) / 60.0) * 100.0)));
        pbVuMeter.setProgress(pct);
    }

    private void applyStatusUi(String st) {
        boolean isIdle = "IDLE".equals(st);
        boolean isErr = st.startsWith("ERROR") || st.contains("putus");
        boolean isRxStandby = st.contains("RX STANDBY");
        boolean isLive = st.contains("LIVE") || st.contains("PLAYING");

        tvStatus.setText(isIdle ? "Standby" : st);
        active = !isIdle && !st.startsWith("ERROR");

        if (isLive) {
            tvBadgeText.setText("ON AIR");
            tvBadgeText.setTextColor(Color.parseColor("#BBF7D0"));
            vStatusLed.setBackgroundColor(Color.parseColor("#10B981"));
            tvStatus.setTextColor(Color.parseColor("#10B981"));
        } else if (isRxStandby) {
            tvBadgeText.setText("LISTENING");
            tvBadgeText.setTextColor(Color.parseColor("#BBF7D0"));
            vStatusLed.setBackgroundColor(Color.parseColor("#10B981"));
            tvStatus.setTextColor(Color.parseColor("#10B981"));
        } else if (isErr) {
            tvBadgeText.setText(st.startsWith("ERROR") ? "ERROR" : "RETRY");
            tvBadgeText.setTextColor(Color.parseColor("#FECACA"));
            vStatusLed.setBackgroundColor(Color.parseColor("#EF4444"));
            tvStatus.setTextColor(Color.parseColor("#EF4444"));
        } else if (active) {
            tvBadgeText.setText("SYNCING");
            tvBadgeText.setTextColor(Color.parseColor("#BFDBFE"));
            vStatusLed.setBackgroundColor(Color.parseColor("#60A5FA"));
            tvStatus.setTextColor(Color.parseColor("#60A5FA"));
        } else {
            tvBadgeText.setText("STANDBY");
            tvBadgeText.setTextColor(Color.parseColor("#D1D5DB"));
            vStatusLed.setBackgroundColor(Color.parseColor("#525866"));
            tvStatus.setTextColor(Color.parseColor("#9AA1AD"));
            updateMeterUi(-90.0);
        }

        btnToggle.setText(active ? "STOP" : "PUTAR");
        btnToggle.setBackgroundResource(active ? R.drawable.bg_btn_crimson : R.drawable.bg_btn_amber);
        btnToggle.setTextColor(active ? Color.parseColor("#FEE2E2") : Color.WHITE);

        boolean editable = !active;
        rbSender.setEnabled(editable);
        rbReceiver.setEnabled(editable);
        rbStereo.setEnabled(editable);
        rbMono.setEnabled(editable);
        etTargetIp.setEnabled(editable);
        btnScan.setEnabled(editable);
    }

    private void renderDiscoveredList(List<MdnsHelper.ReceiverEndpoint> list) {
        llReceiverList.removeAllViews();
        if (list.isEmpty()) {
            tvScanHint.setVisibility(View.VISIBLE);
            tvScanHint.setText("Tidak ada receiver ditemukan di LAN");
            return;
        }
        tvScanHint.setVisibility(View.GONE);
        String selectedIp = etTargetIp.getText().toString().trim();
        for (MdnsHelper.ReceiverEndpoint ep : list) {
            String targetValue = ep.ctrlPort != VirtualAuxProtocol.DEFAULT_CTRL_PORT
                    ? (ep.host + ":" + ep.ctrlPort)
                    : ep.host;
            boolean selected = ep.host.equals(selectedIp) || targetValue.equals(selectedIp);
            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setPadding(24, 18, 24, 18);
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            lp.topMargin = 10;
            row.setLayoutParams(lp);
            row.setBackgroundResource(selected ? R.drawable.bg_device_item_selected : R.drawable.bg_device_item);

            View led = new View(this);
            LinearLayout.LayoutParams ledLp = new LinearLayout.LayoutParams(16, 16);
            ledLp.rightMargin = 18;
            led.setLayoutParams(ledLp);
            led.setBackgroundColor(ep.busy ? Color.parseColor("#F59E0B") : Color.parseColor("#10B981"));

            TextView tvName = new TextView(this);
            LinearLayout.LayoutParams nameLp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            tvName.setLayoutParams(nameLp);
            tvName.setText(ep.name);
            tvName.setTextColor(Color.parseColor("#F1F3F5"));
            tvName.setTextSize(13f);
            tvName.setTypeface(Typeface.MONOSPACE, Typeface.BOLD);

            TextView tvMeta = new TextView(this);
            String hostLabel = ep.ctrlPort != VirtualAuxProtocol.DEFAULT_CTRL_PORT
                    ? (ep.host + ":" + ep.ctrlPort)
                    : ep.host;
            tvMeta.setText(hostLabel + (ep.busy ? " · Sibuk" : " · Siap"));
            tvMeta.setTextColor(selected ? Color.parseColor("#93C5FD") : Color.parseColor("#9AA1AD"));
            tvMeta.setTextSize(11f);
            tvMeta.setTypeface(Typeface.MONOSPACE);

            row.addView(led);
            row.addView(tvName);
            row.addView(tvMeta);
            row.setOnClickListener(v -> {
                if (active) return;
                etTargetIp.setText(targetValue);
                renderDiscoveredList(list);
            });
            llReceiverList.addView(row);
        }
    }

    private void pushAudioGain(int volume, boolean muteState) {
        Intent i = new Intent(MainActivity.this, VirtualAuxService.class);
        i.setAction(VirtualAuxService.ACTION_SET_VOLUME);
        i.putExtra(VirtualAuxService.EXTRA_VOLUME, volume);
        i.putExtra(VirtualAuxService.EXTRA_MUTED, muteState);
        startService(i);
    }

    private void updateMuteUi() {
        btnMute.setText(muted ? "MUTE AKTIF" : "MUTE");
        btnMute.setBackgroundResource(muted ? R.drawable.bg_btn_crimson : R.drawable.bg_btn_chassis);
        btnMute.setTextColor(Color.parseColor(muted ? "#FEE2E2" : "#E5E7EB"));
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_main);

        rgMode = findViewById(R.id.rgMode);
        rgChannels = findViewById(R.id.rgChannels);
        rbSender = findViewById(R.id.rbSender);
        rbReceiver = findViewById(R.id.rbReceiver);
        rbStereo = findViewById(R.id.rbStereo);
        rbMono = findViewById(R.id.rbMono);
        panelTarget = findViewById(R.id.panelTarget);
        etTargetIp = findViewById(R.id.etTargetIp);
        btnScan = findViewById(R.id.btnScan);
        tvScanHint = findViewById(R.id.tvScanHint);
        llReceiverList = findViewById(R.id.llReceiverList);
        tvStatus = findViewById(R.id.tvStatus);
        tvVolumeLabel = findViewById(R.id.tvVolumeLabel);
        tvDbLevel = findViewById(R.id.tvDbLevel);
        pbVuMeter = findViewById(R.id.pbVuMeter);
        sbVolume = findViewById(R.id.sbVolume);
        btnVolDown = findViewById(R.id.btnVolDown);
        btnVolUp = findViewById(R.id.btnVolUp);
        btnMute = findViewById(R.id.btnMute);
        btnToggle = findViewById(R.id.btnToggle);
        vStatusLed = findViewById(R.id.vStatusLed);
        tvBadgeText = findViewById(R.id.tvBadgeText);

        mdnsHelper = new MdnsHelper(this);

        List<String> perms = new ArrayList<>();
        if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            perms.add(Manifest.permission.RECORD_AUDIO);
        }
        if (Build.VERSION.SDK_INT >= 33 &&
                checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            perms.add(Manifest.permission.POST_NOTIFICATIONS);
        }
        if (!perms.isEmpty()) {
            requestPermissions(perms.toArray(new String[0]), 100);
        }

        rgMode.setOnCheckedChangeListener((g, id) -> {
            panelTarget.setVisibility(id == R.id.rbSender ? View.VISIBLE : View.GONE);
        });

        btnScan.setOnClickListener(v -> {
            tvScanHint.setVisibility(View.VISIBLE);
            tvScanHint.setText("Mencari receiver...");
            llReceiverList.removeAllViews();
            mdnsHelper.startDiscovery(receivers -> runOnUiThread(() -> {
                if (receivers.isEmpty()) return;
                List<MdnsHelper.ReceiverEndpoint> list = new ArrayList<>(receivers.values());
                if (etTargetIp.getText().toString().trim().isEmpty()) {
                    MdnsHelper.ReceiverEndpoint first = list.get(0);
                    String val = first.ctrlPort != VirtualAuxProtocol.DEFAULT_CTRL_PORT
                            ? (first.host + ":" + first.ctrlPort)
                            : first.host;
                    etTargetIp.setText(val);
                }
                renderDiscoveredList(list);
            }));
            // Cross-subnet Unicast DNS fallback (if mDNS returns nothing across VLANs)
            new Thread(() -> {
                try {
                    for (String cand : new String[]{"Virtual-AUX-RX-01", "virtual-aux-rx-01"}) {
                        java.net.InetAddress addr = java.net.InetAddress.getByName(cand);
                        if (addr instanceof java.net.Inet4Address && !addr.isLoopbackAddress() && !addr.isMulticastAddress()) {
                            String ip = addr.getHostAddress();
                            runOnUiThread(() -> {
                                if (llReceiverList.getChildCount() == 0) {
                                    List<MdnsHelper.ReceiverEndpoint> fb = new ArrayList<>();
                                    fb.add(new MdnsHelper.ReceiverEndpoint(cand, ip, VirtualAuxProtocol.DEFAULT_CTRL_PORT, VirtualAuxProtocol.DEFAULT_RTP_PORT, false));
                                    if (etTargetIp.getText().toString().trim().isEmpty()) etTargetIp.setText(ip);
                                    renderDiscoveredList(fb);
                                }
                            });
                            break;
                        }
                    }
                } catch (Exception ignored) {}
            }).start();
        });

        btnVolDown.setOnClickListener(v -> {
            int next = Math.max(0, sbVolume.getProgress() - 5);
            sbVolume.setProgress(next);
            tvVolumeLabel.setText(String.format(Locale.US, "%3d%%", next));
            pushAudioGain(next, muted);
        });
        btnVolUp.setOnClickListener(v -> {
            int next = Math.min(100, sbVolume.getProgress() + 5);
            sbVolume.setProgress(next);
            tvVolumeLabel.setText(String.format(Locale.US, "%3d%%", next));
            pushAudioGain(next, muted);
        });

        btnMute.setOnClickListener(v -> {
            muted = !muted;
            updateMuteUi();
            pushAudioGain(sbVolume.getProgress(), muted);
        });

        sbVolume.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar seekBar, int progress, boolean fromUser) {
                tvVolumeLabel.setText(String.format(Locale.US, "%3d%%", progress));
                if (fromUser) {
                    if (pendingVolPush != null) uiHandler.removeCallbacks(pendingVolPush);
                    final int val = progress;
                    pendingVolPush = () -> pushAudioGain(val, muted);
                    uiHandler.postDelayed(pendingVolPush, 80);
                }
            }
            @Override public void onStartTrackingTouch(SeekBar seekBar) {}
            @Override
            public void onStopTrackingTouch(SeekBar seekBar) {
                if (pendingVolPush != null) uiHandler.removeCallbacks(pendingVolPush);
                pushAudioGain(seekBar.getProgress(), muted);
            }
        });

        btnToggle.setOnClickListener(v -> {
            Intent i = new Intent(this, VirtualAuxService.class);
            if (active) {
                i.setAction(VirtualAuxService.ACTION_STOP);
                startService(i);
            } else {
                int ch = rbStereo.isChecked() ? 2 : 1;
                i.putExtra(VirtualAuxService.EXTRA_CHANNELS, ch);
                if (rbSender.isChecked()) {
                    VirtualAuxProtocol.HostPort hp = VirtualAuxProtocol.parseHostPort(
                            etTargetIp.getText().toString().trim(), VirtualAuxProtocol.DEFAULT_CTRL_PORT);
                    i.setAction(VirtualAuxService.ACTION_START_SENDER);
                    i.putExtra(VirtualAuxService.EXTRA_TARGET_IP, hp.host);
                    i.putExtra(VirtualAuxService.EXTRA_CTRL_PORT, hp.port);
                } else {
                    i.setAction(VirtualAuxService.ACTION_START_RECEIVER);
                }
                startForegroundService(i);
            }
        });
    }

    @Override
    protected void onResume() {
        super.onResume();
        IntentFilter fStatus = new IntentFilter(VirtualAuxService.ACTION_STATUS_BROADCAST);
        IntentFilter fMeter = new IntentFilter(VirtualAuxService.ACTION_METER_BROADCAST);
        if (Build.VERSION.SDK_INT >= 33) {
            registerReceiver(statusRx, fStatus, RECEIVER_NOT_EXPORTED);
            registerReceiver(meterRx, fMeter, RECEIVER_NOT_EXPORTED);
        } else {
            registerReceiver(statusRx, fStatus);
            registerReceiver(meterRx, fMeter);
        }
    }

    @Override
    protected void onPause() {
        super.onPause();
        unregisterReceiver(statusRx);
        unregisterReceiver(meterRx);
        mdnsHelper.stopDiscovery();
    }
}
