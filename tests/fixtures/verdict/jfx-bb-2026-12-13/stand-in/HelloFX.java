import javafx.application.Application;
import javafx.application.Platform;
import javafx.scene.Scene;
import javafx.scene.control.*;
import javafx.scene.layout.VBox;
import javafx.stage.Stage;
public class HelloFX extends Application {
  public void start(Stage s) {
    Label l = new Label("JavaFX " + System.getProperty("javafx.runtime.version") + " on " + System.getProperty("os.version"));
    Button b = new Button("OK"); TextField t = new TextField("type here");
    s.setScene(new Scene(new VBox(8, l, t, b), 360, 140)); s.setTitle("HelloFX"); s.show();
    System.out.println("shown: " + l.getText() + " pipeline=" + com.sun.prism.GraphicsPipeline.getPipeline().getClass().getSimpleName());
    if (getParameters().getRaw().contains("--quit")) new Thread(() -> { try { Thread.sleep(4000); } catch (Exception e) {} Platform.runLater(Platform::exit); }).start();
  }
  public static void main(String[] a) { launch(a); }
}
