volatile unsigned int counter;

static void delay(unsigned int n) {
    while (n--) counter++;
}

int main(void) {
    unsigned int total = 0;
    for (;;) {
        total += 1;
        delay(100);
    }
    return 0;
}

void Reset_Handler(void) {
    main();
}
