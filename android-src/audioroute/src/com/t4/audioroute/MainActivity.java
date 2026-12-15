package com.t4.audioroute;

import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.BufferedReader;
import java.io.FileOutputStream;
import java.io.FileReader;

/** iPhone 4: pick speaker or headphones. Writes "spk"/"hp" to the FIFO /dev/t4-audio-ctl,
 *  read by the root helper /t4/audio/t4-audio-ctl.sh (init service t4-audio-ctl), which runs t4-audio-route.sh. */
public class MainActivity extends Activity {
    private TextView status;
    private final Handler h = new Handler();

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        LinearLayout l = new LinearLayout(this);
        l.setOrientation(LinearLayout.VERTICAL);
        l.setGravity(Gravity.CENTER_HORIZONTAL);
        l.setPadding(40, 60, 40, 40);
        status = new TextView(this);
        status.setTextSize(22);
        status.setGravity(Gravity.CENTER);
        l.addView(status);
        l.addView(button("Speaker", "spk"));
        l.addView(button("Headphones", "hp"));
        setContentView(l);
        refresh();
    }

    private Button button(String label, final String route) {
        Button btn = new Button(this);
        btn.setText(label);
        btn.setTextSize(26);
        btn.setPadding(0, 40, 0, 40);
        btn.setOnClickListener(new View.OnClickListener() {
            public void onClick(View v) { send(route); }
        });
        return btn;
    }

    private void send(String route) {
        try {
            FileOutputStream f = new FileOutputStream("/dev/t4-audio-ctl");
            f.write((route + "\n").getBytes());
            f.close();
            status.setText("Switching to " + (route.equals("hp") ? "headphones" : "speaker") + "...");
        } catch (Exception e) {
            status.setText("Helper not running:\n" + e.getMessage());
        }
        h.postDelayed(new Runnable() { public void run() { refresh(); } }, 2500);
    }

    private void refresh() {
        String r = "?";
        try {
            BufferedReader br = new BufferedReader(new FileReader("/dev/t4-audio-route"));
            r = br.readLine();
            br.close();
        } catch (Exception e) { }
        status.setText("Output: " + ("hp".equals(r) ? "Headphones" : "spk".equals(r) ? "Speaker" : r));
    }

    @Override protected void onResume() { super.onResume(); refresh(); }
}
