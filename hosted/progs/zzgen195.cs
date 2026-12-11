using System;

public class Program
{
    public static int Main()
    {
        Console.WriteLine("fn=" + typeof(string[]).FullName + " rank=" + typeof(string[]).GetArrayRank());
        Console.WriteLine("fn2=" + typeof(string[,]).FullName + " rank=" + typeof(string[,]).GetArrayRank());
        string[] a = new string[1];
        Console.WriteLine("gt=" + a.GetType().FullName + " rank=" + a.GetType().GetArrayRank());
        Console.WriteLine("is=" + (a is System.Collections.Generic.IList<object>));
        return 0;
    }
}
