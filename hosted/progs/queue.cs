using System;
using System.Collections.Generic;

// Queue<T> and Stack<T> are framework generics that need no EqualityComparer, so they exercise
// the generic-type instantiation path (fields of !0, arrays of !0, index arithmetic) without the
// reflection-driven comparer machinery that Dictionary reaches.
class Program
{
    static int Main()
    {
        Queue<int> q = new Queue<int>();
        for (int i = 0; i < 4; i++) q.Enqueue(i * i);
        int sum = 0;
        while (q.Count > 0) { int v = q.Dequeue(); Console.Write(v); Console.Write('.'); sum += v; }
        Console.WriteLine();
        Console.Write("sum="); Console.WriteLine(sum);
        Console.Write("empty="); Console.WriteLine(q.Count == 0);

        Stack<string> s = new Stack<string>();
        s.Push("a"); s.Push("b"); s.Push("c");
        string joined = "";
        while (s.Count > 0) { joined += s.Pop(); }
        Console.WriteLine(joined);
        Console.Write("peekAfterEmpty="); Console.WriteLine(s.Count);

        List<string> names = new List<string>();
        names.Add("delta"); names.Add("alpha"); names.Add("charlie"); names.Add("bravo");
        names.Sort();
        for (int i = 0; i < names.Count; i++) { Console.Write(names[i]); Console.Write(' '); }
        Console.WriteLine();
        names.Reverse();
        Console.Write(names[0]); Console.Write('|'); Console.Write(names[3]); Console.WriteLine();
        Console.Write("contains="); Console.WriteLine(names.Contains("charlie"));
        return 0;
    }
}
