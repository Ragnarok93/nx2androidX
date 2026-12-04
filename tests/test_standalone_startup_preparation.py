"""First-run status is visual-only; execute the production marker and centering code."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[1] / "nxnative/dm/android/java/org/nx2a"

class StartupPreparationTest(unittest.TestCase):
    def test_startup_checks_and_progress_wiring(self):
        boot = (SOURCE / "BootstrapActivity.java").read_text()
        game = (SOURCE / "GameActivity.java").read_text()
        self.assertIn("StartupPreparation.shouldShow(getNoBackupFilesDir(), DriverSelection.hasRun(getFilesDir()))", boot)
        self.assertLess(boot.index("LinearLayout status = null;"), boot.index("if (StartupPreparation.shouldShow("))
        self.assertLess(boot.index("if (StartupPreparation.shouldShow("), boot.index('ui.page("Preparing game environment"'))
        self.assertLess(boot.index("ui.showBubble(status)"), boot.index("CompanionImporter.prepare(this)"))
        self.assertIn("root.getViewTreeObserver().addOnPreDrawListener", boot)
        self.assertIn("root.post(BootstrapActivity.this::checkDriver)", boot)
        self.assertIn("DriverSelection.read(this, true)", boot)
        self.assertLess(boot.index("startActivity(intent);"), boot.index("StartupPreparation.markComplete("))
        self.assertIn("else if (problem != null) showRecovery(problem);", boot)
        self.assertIn("if (state.incomplete()) showSetup();", boot)
        self.assertIn("extractEmbeddedPack(activity, () -> activity.runOnUiThread(", game)
        self.assertIn("if (dialog[0] != null) dialog[0].dismiss();", game)
        cached = game.index('expected.equals(readText(marker).trim())')
        callback = game.index("if (onExtraction != null) onExtraction.run();")
        self.assertLess(cached, game.index("return;", cached))
        self.assertLess(game.index("return;", cached), callback)
        self.assertLess(callback, game.index("EmbeddedPackArchive.extractAndDigest"))
        self.assertIn("embeddedPackReady();", game)

    def test_first_run_and_upgrade_marker(self):
        java=shutil.which("java")
        if not java: self.skipTest("Java unavailable")
        compiler=[shutil.which("javac")] if shutil.which("javac") else [java,"-m","jdk.compiler/com.sun.tools.javac.Main"]
        harness=r'''
package org.nx2a;
import java.io.*;
public final class StartupHarness {
    public static void main(String[] args) throws Exception {
        File root = new File(args[0]);
        File dir = new File(root,"no-backup"); assert dir.mkdir();
        assert StartupPreparation.shouldShow(dir,false);
        assert StartupPreparation.shouldShow(dir,false);
        assert !StartupPreparation.shouldShow(dir,true);
        assert StartupPreparation.shouldShow(dir,false);
        StartupPreparation.markComplete(dir);
        assert !StartupPreparation.shouldShow(dir,false);
        StartupPreparation.markComplete(dir);
        File receipt = new File(dir,"startup-prepared-v1"); assert receipt.delete();
        assert StartupPreparation.shouldShow(dir,false);
        assert receipt.mkdir();
        try { StartupPreparation.markComplete(dir); throw new AssertionError("invalid marker accepted"); }
        catch (IOException expected) { }
        assert StartupPreparation.shouldShow(dir,false);
        assert receipt.delete();
        StartupPreparation.markComplete(dir); assert !StartupPreparation.shouldShow(dir,false);
    }
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp);p=root/"StartupHarness.java";p.write_text(harness)
            subprocess.run([*compiler,"-d",tmp,str(SOURCE/"StartupPreparation.java"),str(p)],check=True)
            subprocess.run([java,"-ea","-cp",tmp,"org.nx2a.StartupHarness",tmp],check=True,timeout=10)

    def test_bubble_centering_and_empty_repeat_launch(self):
        java=shutil.which("java")
        if not java: self.skipTest("Java unavailable")
        compiler=[shutil.which("javac")] if shutil.which("javac") else [java,"-m","jdk.compiler/com.sun.tools.javac.Main"]
        source=(SOURCE/"GameUi.java").read_text()
        a=source.index("showBubble(LinearLayout content)")
        a=source.rfind("\n",0,a)+1
        fn=source[a:source.index("\n    }",a)+6]
        fixture=r'''
class ViewGroup {
 static class LayoutParams {
  static final int MATCH_PARENT=-1,WRAP_CONTENT=-2;
  int width,height; LayoutParams(int w,int h){width=w;height=h;}
 }
}
class Gravity {static final int CENTER=17;}
class LinearLayout {}
class Insets {
 int left,top,right,bottom;Insets(int l,int t,int r,int b){left=l;top=t;right=r;bottom=b;}
 int getSystemWindowInsetLeft(){return left;} int getSystemWindowInsetTop(){return top;}
 int getSystemWindowInsetRight(){return right;} int getSystemWindowInsetBottom(){return bottom;}
}
class FrameLayout extends ViewGroup {
 static class LayoutParams extends ViewGroup.LayoutParams {
  int gravity,left,top,right,bottom;
  LayoutParams(int w,int h,int g){super(w,h);gravity=g;}
  void setMargins(int l,int t,int r,int b){left=l;top=t;right=r;bottom=b;}
 }
 interface Listener {Insets apply(FrameLayout v,Insets i);}
 Listener listener;LayoutParams panel;int l,t,r,b,children;boolean requested;
 FrameLayout(Activity a){} void setBackgroundColor(int c){}
 void setOnApplyWindowInsetsListener(Listener l){listener=l;}
 void setPadding(int l,int t,int r,int b){this.l=l;this.t=t;this.r=r;this.b=b;}
 void addView(Object child,LayoutParams p){if(child==null)throw new AssertionError();children++;panel=p;}
 void requestApplyInsets(){requested=true;}
}
class Activity {
 FrameLayout root; ViewGroup.LayoutParams layout;
 void setContentView(FrameLayout v){root=v;layout=null;}
 void setContentView(FrameLayout v,ViewGroup.LayoutParams p){root=v;layout=p;}
}
public class CenterHarness {
 final Activity activity=new Activity(); final int background=0;
 int dp(int x){return x;} Object bubble(LinearLayout content){if(content==null)throw new AssertionError("blank startup must not construct a panel");return content;}
'''
        cases=r'''
 public static void main(String[] args){
  CenterHarness ui=new CenterHarness();ui.showBubble(new LinearLayout());
  FrameLayout f=ui.activity.root; f.listener.apply(f,new Insets(40,10,0,30));
  assert f.l==40 && f.r==40 && f.t==30 && f.b==30 : "asymmetric insets shift the centered panel";
  assert ui.activity.layout.width==-1 && ui.activity.layout.height==-1;
  assert f.panel.gravity==Gravity.CENTER && f.panel.left==f.panel.right && f.panel.top==f.panel.bottom && f.children==1 && f.requested;
  f.listener.apply(f,new Insets(0,0,18,0));assert f.l==18 && f.r==18 && f.t==0 && f.b==0;
  ui.showBubble(null);assert ui.activity.root.children==0 && ui.activity.layout.width==-1 && ui.activity.layout.height==-1;
 }
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"CenterHarness.java";p.write_text(fixture+fn+cases)
            subprocess.run([*compiler,"-d",tmp,str(p)],check=True)
            subprocess.run([java,"-ea","-cp",tmp,"CenterHarness"],check=True,timeout=10)

    def test_immersive_mode_before_window_attachment(self):
        java=shutil.which("java")
        if not java: self.skipTest("Java unavailable")
        compiler=[shutil.which("javac")] if shutil.which("javac") else [java,"-m","jdk.compiler/com.sun.tools.javac.Main"]
        source=(SOURCE/"BootstrapActivity.java").read_text()
        a=source.index('    @SuppressWarnings("deprecation")\n    private void enterImmersiveMode()')
        fn=source[a:source.index("\n    }",a)+6]
        fixture=r'''
class Build { static class VERSION { static int SDK_INT = 37; } }
class WindowInsets { static class Type { static int systemBars(){return 7;} } }
class WindowInsetsController {
    static final int BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE=2;
    int behavior, hidden;
    void setSystemBarsBehavior(int b){behavior=b;}
    void hide(int mask){hidden=mask;}
}
class View {
    static final int SYSTEM_UI_FLAG_LAYOUT_STABLE=1,SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN=2,
        SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION=4,SYSTEM_UI_FLAG_FULLSCREEN=8,
        SYSTEM_UI_FLAG_HIDE_NAVIGATION=16,SYSTEM_UI_FLAG_IMMERSIVE_STICKY=32;
    boolean attached;
    int flags;
    WindowInsetsController controller=new WindowInsetsController();
    WindowInsetsController getWindowInsetsController(){return attached?controller:null;}
    void setSystemUiVisibility(int f){flags=f;}
}
class Window {
    View decor;
    boolean fits=true;
    View getDecorView(){if(decor==null)decor=new View();return decor;}
    void setDecorFitsSystemWindows(boolean f){fits=f;}
    WindowInsetsController getInsetsController(){return decor.getWindowInsetsController();}
}
public class LifecycleHarness {
    Window window=new Window(); Window getWindow(){return window;}
'''
        cases=r'''
    public static void main(String[] args){
        for(int api:new int[]{30,37}){
            Build.VERSION.SDK_INT=api;
            LifecycleHarness a=new LifecycleHarness();
            assert a.window.decor==null;
            a.enterImmersiveMode();
            assert !a.window.fits;
            View decor=a.window.getDecorView();
            assert decor.controller.hidden==0;
            a.enterImmersiveMode();
            assert decor.controller.hidden==0;
            decor.attached=true;
            a.enterImmersiveMode();
            assert decor.controller.hidden==7&&decor.controller.behavior==2;
            decor.attached=false;
            a.enterImmersiveMode();
        }
        Build.VERSION.SDK_INT=29;
        LifecycleHarness legacy=new LifecycleHarness(); legacy.enterImmersiveMode();
        assert legacy.window.decor.flags==63;
        System.out.println("API 29/30/37 early, unattached and attached lifecycle PASS");
    }
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"LifecycleHarness.java";p.write_text(fixture+fn+"\n"+cases)
            subprocess.run([*compiler,"-d",tmp,str(p)],check=True)
            subprocess.run([java,"-ea","-cp",tmp,"LifecycleHarness"],check=True,timeout=10)
        # The actual Activity must also install its content before asking for
        # immersive mode, and retry once the window is resumed or focused.
        create=source[source.index("protected void onCreate("):source.index("protected void onSaveInstanceState(")]
        self.assertLess(create.index("ui.showBubble(status)"),create.index("enterImmersiveMode();"))
        self.assertIn("if (hasFocus) enterImmersiveMode();",source)
