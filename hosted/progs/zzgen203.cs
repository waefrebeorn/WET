using System;

public static class Program
{
    public static int Main()
    {
        dynamic[] c = new dynamic[] { (byte)1, 7 };
        int total = 0;
        foreach (var v in c)
        {
            total += v;
        }
        Console.WriteLine(total);
        return total == 8 ? 0 : 1;
    }
}
