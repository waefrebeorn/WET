using System;
class T {
    public static void Main () {
        var s = new AppDomainSetup ();
        s.ApplicationBase = "BASEQ";
        Console.WriteLine ("val=" + s.ApplicationBase);
        s.PrivateBinPath = "BINQ";
        Console.WriteLine ("bin=" + s.PrivateBinPath);
    }
}
