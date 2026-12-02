using System;
class P {
  static object gate = new object();
  static void Main() {
    lock (gate) { Console.WriteLine("in"); }
    int x = 0;
    lock (gate) { x = 7; }
    Console.WriteLine("x=" + x);
  }
}
