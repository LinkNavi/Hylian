class Cat {
    public int n;
    public void run() { }
    public naked void halt() { }
    public int? maybe() { return nil; }
}

int main() {
    Cat c;
    c.run();
    return 0;
}
