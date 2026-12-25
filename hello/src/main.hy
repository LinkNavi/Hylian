include {
    std.io,
    std.os.fs,
}

void main() {
    println("Hello from hello!");
    str txt = read_all("/home/link/privRepo.py");
    println(txt);
}
