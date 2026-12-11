using System;
struct Program {
    static int Test<T> (T o) {
        Console.WriteLine ("  boxin=" + (o is object));
        Console.WriteLine ("  isnul=" + (o is Program?));
        Console.WriteLine ("  isprog=" + (o is Program));
        return o is Program? ? 1 : 2;
    }
    public static void Main () {
        Program? a = new Program ();
        object ob = (object) a;
        Console.WriteLine ("direct=" + (ob is Program?));
        Console.WriteLine ("dprog=" + (ob is Program));
        Console.WriteLine ("t=" + Test (a));
        Console.WriteLine ("t5=" + Test (5));
    }
}
