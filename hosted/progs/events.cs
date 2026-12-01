using System;

class Counter
{
    public int Value;
    public event Action<int> Changed;

    public void Add(int n)
    {
        Value += n;
        var h = Changed;
        if (h != null) h(Value);
    }
}

class Program
{
    static int log1, log2;

    static void OnFirst(int v) { log1 += v; }
    static void OnSecond(int v) { log2 += v * 10; }

    static void Main()
    {
        var c = new Counter();
        c.Changed += OnFirst;
        c.Changed += OnSecond;
        c.Add(3);
        Console.WriteLine("v=" + c.Value + " l1=" + log1 + " l2=" + log2);

        c.Changed -= OnFirst;
        c.Add(4);
        Console.WriteLine("l1=" + log1 + " l2=" + log2);

        Action a = () => Console.WriteLine("a");
        Action b = () => Console.WriteLine("b");
        Action both = a + b;
        both();
        Action only = both - a;
        only();
        Console.WriteLine((both == null).ToString() + (only == null).ToString());

        Func<int, int, int> add = (x, y) => x + y;
        Func<int, int, int> mul = (x, y) => x * y;
        Console.WriteLine(add(2, 3).ToString() + mul(2, 3).ToString());

        Predicate<string> empty = s => s.Length == 0;
        Console.WriteLine(empty("").ToString() + empty("x").ToString());
    }
}
