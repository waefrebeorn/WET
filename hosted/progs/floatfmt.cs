using System;
class T {
    static void P<S>(S s) { Console.WriteLine(s); }
    static void Main() {
        P(3.1415F);
        object o = 3.1415F;
        Console.WriteLine(o);
        Console.WriteLine(3.1415F);
        Console.WriteLine((double)3.1415F);
        Console.WriteLine(1.5F);
        Console.WriteLine(0.1F);
        Console.WriteLine(1e20F);
    }
}