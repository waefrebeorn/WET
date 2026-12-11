using System;
class Foo {
    public static void Main () {
        object o = (object) IntPtr.Zero;
        Console.WriteLine ("t1=" + o.GetType ());
        Console.WriteLine ("t2=" + typeof (IntPtr));
        Console.WriteLine ("is=" + (o is IntPtr));
        Console.WriteLine ("eq=" + o.Equals (IntPtr.Zero));
    }
}
