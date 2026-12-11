using System;
using System.Collections.Generic;

public class Program
{
    public static int Main()
    {
        object sarr = new string[] { "x" };
        Console.WriteLine("gt=" + sarr.GetType().FullName + " rank=" + sarr.GetType().GetArrayRank());
        Console.WriteLine("isobj=" + (sarr is IList<object>));
        Console.WriteLine("isstr=" + (sarr is IList<string>));
        string[] sa = (string[])sarr;
        Console.WriteLine("cast=" + (sa != null) + " isobj2=" + (sa is IList<object>));
        return 0;
    }
}
