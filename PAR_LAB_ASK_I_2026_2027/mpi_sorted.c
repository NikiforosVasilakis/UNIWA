/*
 * Εισαγωγή στον Παράλληλο Υπολογισμό - Άσκηση I, 2026-2027
 * Παράλληλος έλεγχος ταξινόμησης με MPI point-to-point επικοινωνία.
 *
 * Compile: mpicc -std=c11 -O2 -Wall -Wextra -Wpedantic mpi_sorted.c -o mpi_sorted
 * Run:     mpiexec -n 4 ./mpi_sorted
 *
 * Κάθε διεργασία παίρνει συνεχόμενο τμήμα χωρίς αρχική επικάλυψη.
 * Ελέγχει τα εσωτερικά ζεύγη και, εκτός της πρώτης, το ζεύγος με το
 * τελευταίο στοιχείο της προηγούμενης διεργασίας. Έτσι κάθε ζεύγος
 * ελέγχεται ακριβώς μία φορά και οι φόρτοι διαφέρουν το πολύ κατά 1.
 * Οι δείκτες της εξόδου ξεκινούν από το 0, όπως στην εκφώνηση.
 */

#include <mpi.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { TAG_COMMAND = 10, TAG_DATA = 20, TAG_BOUNDARY = 30, TAG_RESULT = 40 };

/* Επιστρέφει 1 για έγκυρο int, 0 για EOF, -1 για μη έγκυρο token.
 * Καταναλώνει ολόκληρο το token, ακόμη και αν είναι υπερβολικά μεγάλο. */
static int read_integer(int *value)
{
    char token[128];
    size_t used = 0;
    int c, too_long = 0;
    char *end;
    long parsed;

    do { c = getchar(); } while (c != EOF && isspace((unsigned char)c));
    if (c == EOF) return 0;
    do {
        if (used + 1 < sizeof(token)) token[used++] = (char)c;
        else too_long = 1;
        c = getchar();
    } while (c != EOF && !isspace((unsigned char)c));
    token[used] = '\0';
    if (too_long) return -1;
    errno = 0;
    parsed = strtol(token, &end, 10);
    if (errno == ERANGE || end == token || *end != '\0' ||
        parsed < INT_MIN || parsed > INT_MAX) return -1;
    *value = (int)parsed;
    return 1;
}

/* Επαναλαμβάνει την εισαγωγή χωρίς να αφήνει λάθος tokens στην είσοδο. */
static int ask_integer(const char *prompt, int minimum, int maximum, int *value)
{
    for (;;) {
        int status;
        if (*prompt != '\0') {
            /* Και newline: ο MPI launcher μπορεί να προωθεί πλήρεις γραμμές. */
            puts(prompt);
            fflush(stdout);
        }
        status = read_integer(value);
        if (status == 0) return 0;
        if (status == 1 && *value >= minimum && *value <= maximum) return 1;
        printf("Invalid input: enter an integer in [%d, %d].\n", minimum, maximum);
        fflush(stdout);
    }
}

static int *allocate_integers(int count)
{
    int *data;
    if (count == 0) return NULL;
    if ((size_t)count > SIZE_MAX / sizeof(int)) {
        fputs("Array size overflow.\n", stderr);
        MPI_Abort(MPI_COMM_WORLD, EXIT_FAILURE);
        exit(EXIT_FAILURE);
    }
    data = malloc((size_t)count * sizeof(*data));
    if (data == NULL) {
        fputs("Not enough memory.\n", stderr);
        MPI_Abort(MPI_COMM_WORLD, EXIT_FAILURE);
        exit(EXIT_FAILURE);
    }
    return data;
}

static int block_count(int n, int p, int rank)
{
    return n / p + (rank < n % p ? 1 : 0);
}

static int block_start(int n, int p, int rank)
{
    int remainder = n % p;
    return rank * (n / p) + (rank < remainder ? rank : remainder);
}

/* Μόνο ο rank 0 καλεί αυτή τη συνάρτηση. Το 0 σημαίνει τερματισμό.
 * Οι υπόλοιποι περιμένουν ένα command, ακόμη και σε EOF κατά την εισαγωγή. */
static int read_problem(int **sequence)
{
    int choice, n;
    *sequence = NULL;
    puts("\n1. Continue\n2. Exit");
    if (!ask_integer("Choice:", 1, 2, &choice) || choice == 2) return 0;
    if (!ask_integer("N (positive integer):", 1, INT_MAX, &n)) return 0;
    *sequence = allocate_integers(n);
    printf("Enter %d integers (separated by spaces or newlines):\n", n);
    fflush(stdout);
    for (int i = 0; i < n; ++i) {
        if (!ask_integer("", INT_MIN, INT_MAX, &(*sequence)[i])) {
            free(*sequence);
            *sequence = NULL;
            puts("End of input: incomplete sequence, exiting.");
            return 0;
        }
    }
    return n;
}

int main(int argc, char **argv)
{
    int rank, p;
    MPI_Init(&argc, &argv);
    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    MPI_Comm_size(MPI_COMM_WORLD, &p);
    if (rank == 0) printf("MPI sorted-sequence checker | processes: %d\n", p);

    for (;;) {
        int n = 0, local_count, start;
        int *sequence = NULL, *local;
        int result[3] = { -1, 0, 0 }; /* Πρώτος δείκτης, αριστερή, δεξιά τιμή. */

        /* Ο N λειτουργεί και ως command: 0 = έξοδος, N > 0 = νέο πρόβλημα. */
        if (rank == 0) {
            n = read_problem(&sequence);
            for (int other = 1; other < p; ++other)
                MPI_Send(&n, 1, MPI_INT, other, TAG_COMMAND, MPI_COMM_WORLD);
        } else {
            MPI_Recv(&n, 1, MPI_INT, 0, TAG_COMMAND, MPI_COMM_WORLD,
                     MPI_STATUS_IGNORE);
        }
        if (n == 0) break;

        local_count = block_count(n, p, rank);
        start = block_start(n, p, rank);
        local = allocate_integers(local_count);

        /* Αρχική κατανομή: κάθε στοιχείο στέλνεται σε έναν μόνο ιδιοκτήτη. */
        if (rank == 0) {
            memcpy(local, sequence, (size_t)local_count * sizeof(*local));
            for (int other = 1; other < p; ++other) {
                int count = block_count(n, p, other);
                if (count > 0)
                    MPI_Send(sequence + block_start(n, p, other), count,
                             MPI_INT, other, TAG_DATA, MPI_COMM_WORLD);
            }
            /* Το συνολικό input δεν διατηρείται ως δεύτερο αντίγραφο. */
            free(sequence);
        } else if (local_count > 0) {
            MPI_Recv(local, local_count, MPI_INT, 0, TAG_DATA,
                     MPI_COMM_WORLD, MPI_STATUS_IGNORE);
        }

        if (local_count > 0) {
            int active = n < p ? n : p;
            int previous = rank > 0 ? rank - 1 : MPI_PROC_NULL;
            int next = rank + 1 < active ? rank + 1 : MPI_PROC_NULL;
            int previous_last = 0;

            /* Μόνο μετά τη διανομή ανταλλάσσεται ένα στοιχείο ορίου.
             * Το Sendrecv αποφεύγει κυκλική αναμονή μεταξύ γειτόνων. */
            MPI_Sendrecv(&local[local_count - 1], 1, MPI_INT, next, TAG_BOUNDARY,
                         &previous_last, 1, MPI_INT, previous, TAG_BOUNDARY,
                         MPI_COMM_WORLD, MPI_STATUS_IGNORE);

            if (rank > 0 && previous_last > local[0]) {
                result[0] = start - 1;
                result[1] = previous_last;
                result[2] = local[0];
            }

            /* Δεν σταματάμε πρόωρα: εκτελούνται ακριβώς N-1 συγκρίσεις
             * συνολικά, με ισοκατανεμημένο φόρτο ανεξάρτητα από τις τιμές. */
            for (int i = 0; i < local_count - 1; ++i) {
                if (local[i] > local[i + 1] && result[0] == -1) {
                    result[0] = start + i;
                    result[1] = local[i];
                    result[2] = local[i + 1];
                }
            }
        }
        free(local);

        /* Συγκέντρωση με απλά μηνύματα και εύρεση του ελάχιστου δείκτη. */
        if (rank == 0) {
            for (int other = 1; other < p; ++other) {
                int received[3];
                MPI_Recv(received, 3, MPI_INT, other, TAG_RESULT,
                         MPI_COMM_WORLD, MPI_STATUS_IGNORE);
                if (received[0] >= 0 &&
                    (result[0] == -1 || received[0] < result[0]))
                    memcpy(result, received, sizeof(result));
            }
            if (result[0] == -1) puts("Result: yes");
            else {
                puts("Result: no");
                printf("First inversion: i=%d (T[%d]=%d > T[%d]=%d)\n",
                       result[0], result[0], result[1], result[0] + 1, result[2]);
            }
        } else {
            MPI_Send(result, 3, MPI_INT, 0, TAG_RESULT, MPI_COMM_WORLD);
        }
    }

    if (rank == 0) puts("Goodbye.");
    MPI_Finalize();
    return EXIT_SUCCESS;
}
