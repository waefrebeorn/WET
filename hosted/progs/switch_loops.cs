using System;
class Program {
    static string Name(int k) {
        switch (k) {
            case 0: return "zero";
            case 1: return "one";
            case 2: return "two";
            default: return "many";
        }
    }
    static void Main() {
        int acc = 0;
        for (int i = 0; i < 10; i++) { if (i % 2 == 0) continue; acc += i; }
        int j = 0;
        while (j < 3) { acc++; j++; }
        do { acc += 10; } while (false);
        Console.WriteLine(acc.ToString());
        for (int k = -1; k < 4; k++) Console.WriteLine(Name(k));
    }
}
