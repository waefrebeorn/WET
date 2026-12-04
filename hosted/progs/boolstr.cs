using System;
class T {
    static void Main() {
        object o = true;
        Console.WriteLine("obj=" + o.ToString());
        Console.WriteLine("join=" + String.Join(",", new object[] { true, false, 1 }));
        Console.WriteLine("concat=" + ("x" + true));
        Console.WriteLine("fmt=" + String.Format("{0}|{1}", true, false));
        bool b = false; Console.WriteLine("bool=" + b.ToString());
    }
}