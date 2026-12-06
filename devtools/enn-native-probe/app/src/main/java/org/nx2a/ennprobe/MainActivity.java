package org.nx2a.ennprobe;
import android.app.Activity;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.content.Intent;
import android.net.Uri;
import android.widget.*;
import android.view.ViewGroup;
import android.util.Log;
import java.io.*;
public final class MainActivity extends Activity {
 private static final String MODEL="/vendor/etc/midas/SRIBMidas_aiUPSCALER_2X_V210_FP16_root_eden611.nnc";
 private static native String runNative(String path,int fd,int runs);
 private TextView output; private Button run,pick; private boolean busy;
 @Override public void onCreate(Bundle state){super.onCreate(state); LinearLayout l=new LinearLayout(this);l.setOrientation(LinearLayout.VERTICAL);l.setPadding(24,24,24,24);run=new Button(this);run.setText("Test installed 2× model");pick=new Button(this);pick.setText("Select local NNC model");output=new TextView(this);output.setTextIsSelectable(true);output.setText("Native ENN probe — no root; synthetic input only.\n");l.addView(run);l.addView(pick);ScrollView scroll=new ScrollView(this);scroll.addView(output);l.addView(scroll,new LinearLayout.LayoutParams(-1,0,1));setContentView(l);run.setOnClickListener(v->start(null));pick.setOnClickListener(v->{Intent i=new Intent(Intent.ACTION_OPEN_DOCUMENT);i.setType("*/*");i.addCategory(Intent.CATEGORY_OPENABLE);startActivityForResult(i,1);});}
 @Override protected void onActivityResult(int req,int result,Intent data){super.onActivityResult(req,result,data);if(req==1&&result==RESULT_OK&&data!=null)start(data.getData());}
 private void start(Uri uri){if(busy)return;busy=true;run.setEnabled(false);pick.setEnabled(false);output.setText("Running native probe. See adb logcat tag EnnNativeProbe.\n");new Thread(()->{String text;try{System.loadLibrary("ennprobe");if(uri==null)text=runNative(MODEL,-1,30);else try(ParcelFileDescriptor fd=getContentResolver().openFileDescriptor(uri,"r")){if(fd==null)throw new IOException("No file descriptor");text=runNative("selected",fd.getFd(),30);}}catch(Exception|LinkageError e){text="FAIL: "+e;Log.e("EnnNativeProbe",text,e);}final String report=text;try(FileOutputStream out=openFileOutput("enn-probe.txt",MODE_PRIVATE)){out.write(report.getBytes(java.nio.charset.StandardCharsets.UTF_8));}catch(IOException e){Log.e("EnnNativeProbe","Report write failed",e);}runOnUiThread(()->{output.setText(report);busy=false;run.setEnabled(true);pick.setEnabled(true);});},"enn-test").start();}
}
