using System;
using System.Collections.Generic;

public class Program
{
    static void Dump(Type t)
    {
        Console.WriteLine("== " + t.FullName);
        foreach (Type i in t.GetInterfaces())
            Console.WriteLine("  " + i.FullName);
        Console.WriteLine("  base=" + (t.BaseType != null ? t.BaseType.FullName : "null"));
    }

    public static int Main()
    {
        Dump(typeof(int[]));
        Dump(typeof(string[]));
        Dump(typeof(object[]));
        Dump(typeof(byte[]));
        return 0;
    }
}
