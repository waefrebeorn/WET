using System;
using System.Collections.Generic;
class Program {
    static void Main() {
        List<int> xs = new List<int>();
        for (int i = 0; i < 5; i++) xs.Add(i * i);
        int s = 0;
        foreach (int x in xs) s += x;
        Console.WriteLine("n=" + xs.Count + " sum=" + s);
        Console.WriteLine(xs[3].ToString());
    }
}
