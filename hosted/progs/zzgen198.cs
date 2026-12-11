using System;

public class Program
{
    static void Thrower()
    {
        throw new InvalidOperationException("boom", new ArgumentException("inner1"));
    }

    public static int Main()
    {
        try { Thrower(); }
        catch (Exception e) { Console.WriteLine(e.ToString()); }
        return 0;
    }
}
