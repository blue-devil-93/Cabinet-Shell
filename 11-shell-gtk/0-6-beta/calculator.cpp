/*
 * Calculator -- the MATE Calculator (mate-calc) brought into this tree.
 *
 * Upstream mate-calc is a GApplication with GResource UI files, GSettings
 * schemas, MPFR/MPC arbitrary precision numbers and libsoup currency
 * downloads.  None of that fits a single .exe that ships next to the shell,
 * so this is a port of what makes mate-calc recognisable, not a copy of its
 * build system:
 *
 *   - the Basic and Advanced button panels, at the same grid positions and
 *     with the same labels as src/buttons-basic.ui and buttons-advanced.ui
 *     (Clear, Undo, ÷ × − +, ( ), x², √, π, e, x^y, 1/x, n!, |x|, mod);
 *   - the Mode / View menus and the Ctrl+1, Ctrl+2, Ctrl+H, Ctrl+Q, Ctrl+C
 *     and Ctrl+V shortcuts;
 *   - the display that shows the equation with a live "= result" preview
 *     under it, the result replacing the equation when you press =;
 *   - mate-calc's expression rules: implicit multiplication (2π, 3(4+5)),
 *     ^ binding tighter than unary minus (−2^2 = −4), right-associative ^,
 *     postfix ! and the contextual percent (100+10% = 110, 50% = 0.5);
 *   - the history panel, a mode-independent answer (Ans) and DEG/RAD/GRAD.
 *
 * The maths uses long double instead of MPFR, so results are 18 significant
 * digits rather than the thousands mate-calc can show.  Financial,
 * programming and complex-number modes are left out: they need MPC and the
 * upstream panels, and a plain calculator in the shell does not.
 *
 * The engine below the "UI" marker is self-contained; the rest is GTK.
 */

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <gtk/gtk.h>
#include <gdk/gdkkeysyms.h>

#include "gtkui.h"

/* ===================== engine ===================== */

enum NodeKind
{
    N_NUM,
    N_NEG,
    N_ADD,
    N_SUB,
    N_MUL,
    N_DIV,
    N_MOD,
    N_POW,
    N_FACT,
    N_PCT,
    N_FUNC,
};

struct Node
{
    NodeKind kind;
    long double value = 0;
    int a = -1;
    int b = -1;
    std::string name;
};

/* Angle units, in the order the View menu lists them. */
enum AngleUnit
{
    ANGLE_DEGREES = 0,
    ANGLE_RADIANS,
    ANGLE_GRADIANS
};

/* Formats a result the way the display shows it: no trailing zeros, a
 * decimal point only when needed, and scientific notation outside the range
 * a pocket calculator can read. */
static std::string trim_exponent_form (std::string text)
{
    std::string::size_type e = text.find_first_of ("eE");
    std::string mantissa = e == std::string::npos ? text : text.substr (0, e);
    std::string exponent = e == std::string::npos ? "" : text.substr (e);

    if (mantissa.find ('.') != std::string::npos)
    {
        while (!mantissa.empty () && mantissa.back () == '0')
            mantissa.pop_back ();
        if (!mantissa.empty () && mantissa.back () == '.')
            mantissa.pop_back ();
    }

    if (mantissa == "-0")
        mantissa = "0";

    return mantissa + exponent;
}

static std::string format_number (long double value)
{
    if (std::isnan (value))
        return "Not a number";
    if (std::isinf (value))
        return value < 0 ? "-∞" : "∞";

    char buffer[96];
    long double magnitude = fabsl (value);

    if (magnitude != 0 && (magnitude >= 1e15L || magnitude < 1e-9L))
    {
        snprintf (buffer, sizeof buffer, "%.12Le", value);
        return trim_exponent_form (buffer);
    }

    snprintf (buffer, sizeof buffer, "%.12Lf", value);
    return trim_exponent_form (buffer);
}

class Parser
{
public:
    Parser (const std::string &text, AngleUnit unit)
        : text_ (text), unit_ (unit)
    {
    }

    bool run (long double &result, std::string &error)
    {
        pos_ = 0;
        pool_.clear ();
        failed_ = false;
        error_.clear ();

        int root = parse_add ();
        if (root >= 0)
        {
            skip_space ();
            if (pos_ != text_.size () && !failed_)
                fail ("Unexpected input");
        }

        if (failed_ || root < 0)
        {
            error = error_.empty () ? "Invalid input" : error_;
            return false;
        }

        result = eval (root);
        if (failed_)
        {
            error = error_.empty () ? "Invalid input" : error_;
            return false;
        }

        return true;
    }

private:
    std::string text_;
    AngleUnit unit_;
    std::size_t pos_ = 0;
    std::vector<Node> pool_;
    bool failed_ = false;
    std::string error_;

    int node (NodeKind kind)
    {
        pool_.push_back (Node ());
        pool_.back ().kind = kind;
        return (int) pool_.size () - 1;
    }

    int fail (const std::string &message)
    {
        if (!failed_)
        {
            failed_ = true;
            error_ = message;
        }
        return -1;
    }

    void skip_space ()
    {
        while (pos_ < text_.size () && std::isspace ((unsigned char) text_[pos_]))
            pos_++;
    }

    bool at (const char *literal) const
    {
        std::size_t length = std::strlen (literal);
        return text_.compare (pos_, length, literal) == 0;
    }

    static bool starts_identifier (char c)
    {
        return std::isalpha ((unsigned char) c) || c == '_';
    }

    bool starts_primary () const
    {
        if (pos_ >= text_.size ())
            return false;
        char c = text_[pos_];
        if (std::isdigit ((unsigned char) c) || c == '.')
            return true;
        if (c == '(' || starts_identifier (c))
            return true;
        return text_.compare (pos_, 2, "\xCF\x80") == 0; /* π */
    }

    int parse_add ()
    {
        int left = parse_mul ();
        if (left < 0)
            return -1;

        for (;;)
        {
            skip_space ();
            if (pos_ >= text_.size ())
                break;
            char c = text_[pos_];
            if (c != '+' && c != '-')
                break;
            pos_++;

            int right = parse_mul ();
            if (right < 0)
                return -1;

            int n = node (c == '+' ? N_ADD : N_SUB);
            pool_[n].a = left;
            pool_[n].b = right;
            left = n;
        }

        return left;
    }

    int parse_mul ()
    {
        int left = parse_unary ();
        if (left < 0)
            return -1;

        for (;;)
        {
            skip_space ();
            if (pos_ >= text_.size ())
                break;

            char c = text_[pos_];
            NodeKind kind;

            if (c == '*')
            {
                pos_++;
                kind = N_MUL;
            }
            else if (c == '/')
            {
                pos_++;
                kind = N_DIV;
            }
            else if (at ("mod"))
            {
                pos_ += 3;
                kind = N_MOD;
            }
            else if (starts_primary ())
            {
                /* 2π, 3(4+5), 2sin(30): mate-calc multiplies implicitly. */
                kind = N_MUL;
            }
            else
            {
                break;
            }

            int right = parse_unary ();
            if (right < 0)
                return -1;

            int n = node (kind);
            pool_[n].a = left;
            pool_[n].b = right;
            left = n;
        }

        return left;
    }

    int parse_unary ()
    {
        skip_space ();
        if (pos_ < text_.size () && (text_[pos_] == '-' || text_[pos_] == '+'))
        {
            char c = text_[pos_++];
            int value = parse_unary ();
            if (value < 0)
                return -1;
            if (c == '+')
                return value;

            int n = node (N_NEG);
            pool_[n].a = value;
            return n;
        }

        return parse_power ();
    }

    int parse_power ()
    {
        int base = parse_postfix ();
        if (base < 0)
            return -1;

        skip_space ();
        if (pos_ < text_.size () && text_[pos_] == '^')
        {
            pos_++;
            int exponent = parse_unary (); /* 2^-3, 2^3^2 is right-associative */
            if (exponent < 0)
                return -1;

            int n = node (N_POW);
            pool_[n].a = base;
            pool_[n].b = exponent;
            return n;
        }

        return base;
    }

    int parse_postfix ()
    {
        int value = parse_primary ();
        if (value < 0)
            return -1;

        for (;;)
        {
            skip_space ();
            if (pos_ >= text_.size ())
                break;

            NodeKind kind;
            if (text_[pos_] == '!')
                kind = N_FACT;
            else if (text_[pos_] == '%')
                kind = N_PCT;
            else
                break;

            pos_++;
            int n = node (kind);
            pool_[n].a = value;
            value = n;
        }

        return value;
    }

    int parse_primary ()
    {
        skip_space ();
        if (pos_ >= text_.size ())
            return fail ("Unexpected end of expression");

        char c = text_[pos_];

        if (c == '(')
        {
            pos_++;
            int value = parse_add ();
            if (value < 0)
                return -1;
            skip_space ();
            if (pos_ >= text_.size () || text_[pos_] != ')')
                return fail ("Missing closing parenthesis");
            pos_++;
            return value;
        }

        if (std::isdigit ((unsigned char) c) || c == '.')
        {
            const char *start = text_.c_str () + pos_;
            char *end = NULL;
            long double value = std::strtold (start, &end);
            if (end == start)
                return fail ("Invalid number");
            pos_ += (std::size_t) (end - start);

            int n = node (N_NUM);
            pool_[n].value = value;
            return n;
        }

        if (text_.compare (pos_, 2, "\xCF\x80") == 0)
        {
            pos_ += 2;
            int n = node (N_NUM);
            pool_[n].value = acosl (-1.0L);
            return n;
        }

        if (starts_identifier (c))
        {
            std::size_t start = pos_;
            while (pos_ < text_.size () &&
                   (std::isalnum ((unsigned char) text_[pos_]) || text_[pos_] == '_'))
                pos_++;
            std::string name = text_.substr (start, pos_ - start);

            if (name == "pi")
            {
                int n = node (N_NUM);
                pool_[n].value = acosl (-1.0L);
                return n;
            }
            if (name == "e")
            {
                int n = node (N_NUM);
                pool_[n].value = expl (1.0L);
                return n;
            }

            if (!is_function (name))
                return fail ("Unknown function \"" + name + "\"");

            skip_space ();
            int argument;
            if (pos_ < text_.size () && text_[pos_] == '(')
            {
                pos_++;
                argument = parse_add ();
                if (argument < 0)
                    return -1;
                skip_space ();
                if (pos_ >= text_.size () || text_[pos_] != ')')
                    return fail ("Missing closing parenthesis");
                pos_++;
            }
            else
            {
                /* mate-calc accepts "sin 30" as well as "sin(30)". */
                argument = parse_primary ();
                if (argument < 0)
                    return -1;
            }

            int n = node (N_FUNC);
            pool_[n].a = argument;
            pool_[n].name = name;
            return n;
        }

        char message[2] = { c, 0 };
        return fail (std::string ("Unexpected character \"") + message + "\"");
    }

    static bool is_function (const std::string &name)
    {
        static const char *functions[] = {
            "sin", "cos", "tan", "asin", "acos", "atan",
            "sinh", "cosh", "tanh", "ln", "log", "sqrt", "abs",
            "exp", "cbrt", "floor", "ceil", "round", NULL
        };
        for (int i = 0; functions[i]; i++)
            if (name == functions[i])
                return true;
        return false;
    }

    long double to_radians (long double value) const
    {
        switch (unit_)
        {
        case ANGLE_DEGREES:  return value * acosl (-1.0L) / 180.0L;
        case ANGLE_GRADIANS: return value * acosl (-1.0L) / 200.0L;
        default:             return value;
        }
    }

    long double from_radians (long double value) const
    {
        switch (unit_)
        {
        case ANGLE_DEGREES:  return value * 180.0L / acosl (-1.0L);
        case ANGLE_GRADIANS: return value * 200.0L / acosl (-1.0L);
        default:             return value;
        }
    }

    long double factorial (long double value)
    {
        if (value < 0 && value == floorl (value))
        {
            fail ("Invalid input");
            return 0;
        }
        if (value == floorl (value) && value <= 170)
        {
            long double product = 1;
            for (long double i = 2; i <= value; i += 1)
                product *= i;
            return product;
        }
        return tgammal (value + 1);
    }

    /* The right operand of + and - is read relative to the left one when it
     * carries a %, which is how mate-calc makes 100+10% equal 110. */
    bool percent_operand (int index, long double &inner)
    {
        if (pool_[index].kind == N_PCT)
        {
            inner = eval_const_operand (pool_[index].a);
            return true;
        }
        if (pool_[index].kind == N_NEG && pool_[pool_[index].a].kind == N_PCT)
        {
            inner = eval_const_operand (pool_[pool_[index].a].a);
            return true;
        }
        return false;
    }

    long double eval_const_operand (int index)
    {
        /* Only ever called for the operand of a literal %; evaluating it here
         * keeps eval() non-const out of the percent test. */
        return eval_node (index);
    }

    long double eval (int index)
    {
        return eval_node (index);
    }

    long double eval_node (int index)
    {
        const Node &n = pool_[index];

        switch (n.kind)
        {
        case N_NUM:
            return n.value;

        case N_NEG:
            return -eval (n.a);

        case N_ADD:
        {
            long double left = eval (n.a);
            long double percent;
            if (percent_operand (n.b, percent))
                return left + left * percent / 100.0L;
            return left + eval (n.b);
        }

        case N_SUB:
        {
            long double left = eval (n.a);
            long double percent;
            if (percent_operand (n.b, percent))
                return left - left * percent / 100.0L;
            return left - eval (n.b);
        }

        case N_MUL:
            return eval (n.a) * eval (n.b);

        case N_DIV:
        {
            long double left = eval (n.a);
            long double right = eval (n.b);
            if (right == 0)
            {
                fail ("Division by zero");
                return 0;
            }
            return left / right;
        }

        case N_MOD:
        {
            long double left = eval (n.a);
            long double right = eval (n.b);
            if (right == 0)
            {
                fail ("Division by zero");
                return 0;
            }
            return fmodl (left, right);
        }

        case N_POW:
            return powl (eval (n.a), eval (n.b));

        case N_FACT:
            return factorial (eval (n.a));

        case N_PCT:
            return eval (n.a) / 100.0L;

        case N_FUNC:
        {
            long double argument = eval (n.a);
            const std::string &f = n.name;

            if (f == "sin") return sinl (to_radians (argument));
            if (f == "cos") return cosl (to_radians (argument));
            if (f == "tan") return tanl (to_radians (argument));
            if (f == "asin" || f == "acos" || f == "atan")
            {
                if (argument < -1 || argument > 1)
                {
                    fail ("Invalid input");
                    return 0;
                }
                if (f == "asin") return from_radians (asinl (argument));
                if (f == "acos") return from_radians (acosl (argument));
                return from_radians (atanl (argument));
            }
            if (f == "sinh") return sinhl (argument);
            if (f == "cosh") return coshl (argument);
            if (f == "tanh") return tanhl (argument);
            if (f == "ln" || f == "log")
            {
                if (argument <= 0)
                {
                    fail ("Invalid input");
                    return 0;
                }
                return f == "ln" ? logl (argument) : log10l (argument);
            }
            if (f == "sqrt")
            {
                if (argument < 0)
                {
                    fail ("Invalid input");
                    return 0;
                }
                return sqrtl (argument);
            }
            if (f == "abs") return fabsl (argument);
            if (f == "exp") return expl (argument);
            if (f == "cbrt") return cbrtl (argument);
            if (f == "floor") return floorl (argument);
            if (f == "ceil") return ceill (argument);
            if (f == "round") return roundl (argument);

            fail ("Unknown function \"" + f + "\"");
            return 0;
        }
        }

        fail ("Invalid input");
        return 0;
    }
};

/* ===================== UI ===================== */

struct EditAction
{
    enum
    {
        INSERT,
        EVALUATE,
        UNDO,
        CLEAR,
        MEMORY_CLEAR,
        MEMORY_RECALL,
        MEMORY_STORE,
        MEMORY_ADD,
        ANSWER
    };
};

struct CellSpec
{
    const char *label;
    const char *insert;
    int action;
    int width;
};

static CellSpec basic_cells[] = {
    {"7", "7", EditAction::INSERT, 1},
    {"8", "8", EditAction::INSERT, 1},
    {"9", "9", EditAction::INSERT, 1},
    {"÷", "/", EditAction::INSERT, 1},
    {"Undo", NULL, EditAction::UNDO, 1},
    {"Clear", NULL, EditAction::CLEAR, 1},

    {"4", "4", EditAction::INSERT, 1},
    {"5", "5", EditAction::INSERT, 1},
    {"6", "6", EditAction::INSERT, 1},
    {"×", "*", EditAction::INSERT, 1},
    {"(", "(", EditAction::INSERT, 1},
    {")", ")", EditAction::INSERT, 1},

    {"1", "1", EditAction::INSERT, 1},
    {"2", "2", EditAction::INSERT, 1},
    {"3", "3", EditAction::INSERT, 1},
    {"−", "-", EditAction::INSERT, 1},
    {"x²", "^2", EditAction::INSERT, 1},
    {"√", "sqrt(", EditAction::INSERT, 1},

    {"0", "0", EditAction::INSERT, 1},
    {".", ".", EditAction::INSERT, 1},
    {"%", "%", EditAction::INSERT, 1},
    {"+", "+", EditAction::INSERT, 1},
    {"=", NULL, EditAction::EVALUATE, 2},

    {NULL, NULL, 0, 0}
};

static CellSpec advanced_cells[] = {
    {"sin", "sin(", EditAction::INSERT, 1},
    {"cos", "cos(", EditAction::INSERT, 1},
    {"tan", "tan(", EditAction::INSERT, 1},
    {"ln", "ln(", EditAction::INSERT, 1},
    {"log", "log(", EditAction::INSERT, 1},
    {"√", "sqrt(", EditAction::INSERT, 1},
    {"n!", "!", EditAction::INSERT, 1},

    {"π", "π", EditAction::INSERT, 1},
    {"e", "e", EditAction::INSERT, 1},
    {"x²", "^2", EditAction::INSERT, 1},
    {"x^y", "^", EditAction::INSERT, 1},
    {"1/x", "1/(", EditAction::INSERT, 1},
    {"|x|", "abs(", EditAction::INSERT, 1},
    {"mod", " mod ", EditAction::INSERT, 1},

    {"7", "7", EditAction::INSERT, 1},
    {"8", "8", EditAction::INSERT, 1},
    {"9", "9", EditAction::INSERT, 1},
    {"÷", "/", EditAction::INSERT, 1},
    {"(", "(", EditAction::INSERT, 1},
    {")", ")", EditAction::INSERT, 1},
    {"Undo", NULL, EditAction::UNDO, 1},

    {"4", "4", EditAction::INSERT, 1},
    {"5", "5", EditAction::INSERT, 1},
    {"6", "6", EditAction::INSERT, 1},
    {"×", "*", EditAction::INSERT, 1},
    {"MC", NULL, EditAction::MEMORY_CLEAR, 1},
    {"MR", NULL, EditAction::MEMORY_RECALL, 1},
    {"MS", NULL, EditAction::MEMORY_STORE, 1},

    {"1", "1", EditAction::INSERT, 1},
    {"2", "2", EditAction::INSERT, 1},
    {"3", "3", EditAction::INSERT, 1},
    {"−", "-", EditAction::INSERT, 1},
    {"M+", NULL, EditAction::MEMORY_ADD, 1},
    {"Ans", NULL, EditAction::ANSWER, 1},
    {"Clear", NULL, EditAction::CLEAR, 1},

    {"0", "0", EditAction::INSERT, 1},
    {".", ".", EditAction::INSERT, 1},
    {"%", "%", EditAction::INSERT, 1},
    {"+", "+", EditAction::INSERT, 1},
    {"=", NULL, EditAction::EVALUATE, 3},

    {NULL, NULL, 0, 0}
};

struct CalcState
{
    GtkWidget *window = NULL;
    GtkWidget *entry = NULL;
    GtkWidget *preview = NULL;
    GtkWidget *memory_label = NULL;
    GtkWidget *basic_grid = NULL;
    GtkWidget *advanced_grid = NULL;
    GtkWidget *history_scroll = NULL;
    GtkWidget *history_list = NULL;
    GtkWidget *mode_basic_item = NULL;
    GtkWidget *mode_advanced_item = NULL;

    AngleUnit angle_unit = ANGLE_DEGREES;
    long double memory = 0;
    bool has_memory = false;
    long double answer = 0;
    bool has_answer = false;
    bool fresh_result = false;
    bool updating = false;
};

static CalcState calc;

static void update_preview ()
{
    std::string text = gtk_entry_get_text (GTK_ENTRY (calc.entry));
    gtk_style_context_remove_class (gtk_widget_get_style_context (calc.preview),
                                    "calc-error");

    if (text.empty ())
    {
        gtk_label_set_text (GTK_LABEL (calc.preview), "");
        return;
    }

    Parser parser (text, calc.angle_unit);
    long double value;
    std::string error;

    if (parser.run (value, error))
    {
        std::string result = "= " + format_number (value);
        gtk_label_set_text (GTK_LABEL (calc.preview), result.c_str ());
    }
    else
    {
        gtk_label_set_text (GTK_LABEL (calc.preview), "");
    }
}

static void insert_text (const char *text)
{
    /* A digit typed straight after = starts a new calculation, an operator
     * continues from the result -- the same as mate-calc. */
    if (calc.fresh_result && text[0] &&
        (std::isdigit ((unsigned char) text[0]) || text[0] == '.' ||
         std::isalpha ((unsigned char) text[0]) ||
         std::strcmp (text, "π") == 0))
    {
        gtk_entry_set_text (GTK_ENTRY (calc.entry), "");
        calc.fresh_result = false;
    }

    int position = gtk_editable_get_position (GTK_EDITABLE (calc.entry));
    gtk_editable_insert_text (GTK_EDITABLE (calc.entry), text, -1, &position);
    gtk_editable_set_position (GTK_EDITABLE (calc.entry), position);
    gtk_widget_grab_focus (calc.entry);
}

static void history_append (const std::string &equation, const std::string &result)
{
    std::string line = equation + " = " + result;
    GtkWidget *row = gtk_list_box_row_new ();
    GtkWidget *label = gtk_label_new (line.c_str ());
    gtk_label_set_xalign (GTK_LABEL (label), 0.0f);
    gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
    gtk_widget_set_margin_start (label, 6);
    gtk_widget_set_margin_end (label, 6);
    gtk_widget_set_margin_top (label, 2);
    gtk_widget_set_margin_bottom (label, 2);
    gtk_container_add (GTK_CONTAINER (row), label);
    g_object_set_data_full (G_OBJECT (row), "calc-equation",
                            g_strdup (equation.c_str ()), g_free);
    gtk_list_box_insert (GTK_LIST_BOX (calc.history_list), row, -1);
    gtk_widget_show_all (row);
}

static void evaluate ()
{
    std::string text = gtk_entry_get_text (GTK_ENTRY (calc.entry));
    if (text.empty ())
        return;

    Parser parser (text, calc.angle_unit);
    long double value;
    std::string error;

    if (!parser.run (value, error))
    {
        gtk_style_context_add_class (gtk_widget_get_style_context (calc.preview),
                                     "calc-error");
        gtk_label_set_text (GTK_LABEL (calc.preview), error.c_str ());
        return;
    }

    std::string result = format_number (value);
    history_append (text, result);

    calc.answer = value;
    calc.has_answer = true;
    calc.updating = true;
    gtk_entry_set_text (GTK_ENTRY (calc.entry), result.c_str ());
    gtk_editable_set_position (GTK_EDITABLE (calc.entry), -1);
    calc.updating = false;
    calc.fresh_result = true;
    gtk_label_set_text (GTK_LABEL (calc.preview), "");
}

static void update_memory_label ()
{
    gtk_label_set_text (GTK_LABEL (calc.memory_label), calc.has_memory ? "M" : "");
}

static void on_button_clicked (GtkWidget *widget, gpointer)
{
    const CellSpec *cell = (const CellSpec *) g_object_get_data (G_OBJECT (widget), "calc-cell");
    if (!cell)
        return;

    switch (cell->action)
    {
    case EditAction::INSERT:
        insert_text (cell->insert ? cell->insert : cell->label);
        break;

    case EditAction::EVALUATE:
        evaluate ();
        break;

    case EditAction::UNDO:
    {
        int position = gtk_editable_get_position (GTK_EDITABLE (calc.entry));
        if (position > 0)
        {
            gtk_editable_delete_text (GTK_EDITABLE (calc.entry), position - 1, position);
            gtk_editable_set_position (GTK_EDITABLE (calc.entry), position - 1);
        }
        calc.fresh_result = false;
        break;
    }

    case EditAction::CLEAR:
        gtk_entry_set_text (GTK_ENTRY (calc.entry), "");
        calc.fresh_result = false;
        break;

    case EditAction::MEMORY_CLEAR:
        calc.memory = 0;
        calc.has_memory = false;
        update_memory_label ();
        break;

    case EditAction::MEMORY_RECALL:
        if (calc.has_memory)
            insert_text (format_number (calc.memory).c_str ());
        break;

    case EditAction::MEMORY_STORE:
    {
        Parser parser (gtk_entry_get_text (GTK_ENTRY (calc.entry)), calc.angle_unit);
        long double value;
        std::string error;
        if (parser.run (value, error))
        {
            calc.memory = value;
            calc.has_memory = true;
            update_memory_label ();
        }
        break;
    }

    case EditAction::MEMORY_ADD:
    {
        Parser parser (gtk_entry_get_text (GTK_ENTRY (calc.entry)), calc.angle_unit);
        long double value;
        std::string error;
        if (parser.run (value, error))
        {
            calc.memory += value;
            calc.has_memory = true;
            update_memory_label ();
        }
        break;
    }

    case EditAction::ANSWER:
        if (calc.has_answer)
            insert_text (format_number (calc.answer).c_str ());
        break;
    }

    update_preview ();
}

static GtkWidget *make_button (const CellSpec *cell)
{
    GtkWidget *button = gtk_button_new_with_label (cell->label);
    gtk_widget_set_can_focus (button, FALSE);
    gtk_widget_set_focus_on_click (button, FALSE);
    gtk_style_context_add_class (gtk_widget_get_style_context (button), "calc-button");
    if (cell->action == EditAction::EVALUATE)
        gtk_style_context_add_class (gtk_widget_get_style_context (button), "calc-equals");

    g_object_set_data (G_OBJECT (button), "calc-cell", (gpointer) cell);
    g_signal_connect (button, "clicked", G_CALLBACK (on_button_clicked), NULL);
    return button;
}

static GtkWidget *build_grid (CellSpec *cells, int columns)
{
    GtkWidget *grid = gtk_grid_new ();
    gtk_grid_set_row_homogeneous (GTK_GRID (grid), TRUE);
    gtk_grid_set_column_homogeneous (GTK_GRID (grid), TRUE);
    gtk_grid_set_row_spacing (GTK_GRID (grid), 3);
    gtk_grid_set_column_spacing (GTK_GRID (grid), 3);

    int row = 0;
    int column = 0;

    for (int i = 0; cells[i].label; i++)
    {
        int width = cells[i].width > 0 ? cells[i].width : 1;
        if (column + width > columns)
        {
            row++;
            column = 0;
        }

        GtkWidget *button = make_button (&cells[i]);
        gtk_grid_attach (GTK_GRID (grid), button, column, row, width, 1);
        column += width;

        if (column >= columns)
        {
            column = 0;
            row++;
        }
    }

    return grid;
}

static void on_entry_activate (GtkWidget *, gpointer)
{
    evaluate ();
}

static void on_entry_changed (GtkEditable *, gpointer)
{
    if (!calc.updating)
        calc.fresh_result = false;
    update_preview ();
}

static gboolean on_entry_key_press (GtkWidget *, GdkEventKey *event, gpointer)
{
    switch (event->keyval)
    {
    case GDK_KEY_Escape:
        gtk_entry_set_text (GTK_ENTRY (calc.entry), "");
        calc.fresh_result = false;
        return TRUE;

    case GDK_KEY_equal:
    case GDK_KEY_KP_Equal:
        evaluate ();
        return TRUE;

    default:
        break;
    }

    if (calc.fresh_result &&
        ((event->keyval >= GDK_KEY_0 && event->keyval <= GDK_KEY_9) ||
         event->keyval == GDK_KEY_period || event->keyval == GDK_KEY_comma))
    {
        gtk_entry_set_text (GTK_ENTRY (calc.entry), "");
        calc.fresh_result = false;
    }

    return FALSE;
}

static void on_history_row_activated (GtkListBox *, GtkListBoxRow *row, gpointer)
{
    const char *equation = (const char *) g_object_get_data (G_OBJECT (row), "calc-equation");
    if (equation)
    {
        gtk_entry_set_text (GTK_ENTRY (calc.entry), equation);
        gtk_editable_set_position (GTK_EDITABLE (calc.entry), -1);
        calc.fresh_result = false;
        gtk_widget_grab_focus (calc.entry);
    }
}

static void set_mode (bool advanced)
{
    if (advanced)
    {
        gtk_widget_hide (calc.basic_grid);
        gtk_widget_show_all (calc.advanced_grid);
    }
    else
    {
        gtk_widget_hide (calc.advanced_grid);
        gtk_widget_show_all (calc.basic_grid);
    }

    /* Re-fit the window to the panel that is now visible. */
    gtk_window_set_resizable (GTK_WINDOW (calc.window), TRUE);
    gtk_window_resize (GTK_WINDOW (calc.window), 1, 1);
    gtk_window_set_resizable (GTK_WINDOW (calc.window), FALSE);
}

static void on_mode_toggled (GtkCheckMenuItem *item, gpointer data)
{
    if (!gtk_check_menu_item_get_active (item))
        return;
    set_mode (GPOINTER_TO_INT (data) == 1);
}

static void on_angle_toggled (GtkCheckMenuItem *item, gpointer data)
{
    if (!gtk_check_menu_item_get_active (item))
        return;
    calc.angle_unit = (AngleUnit) GPOINTER_TO_INT (data);
    update_preview ();
}

static void on_history_toggled (GtkCheckMenuItem *item, gpointer)
{
    if (gtk_check_menu_item_get_active (item))
        gtk_widget_show (calc.history_scroll);
    else
        gtk_widget_hide (calc.history_scroll);
}

static void on_copy (GtkWidget *, gpointer)
{
    GtkClipboard *clipboard = gtk_clipboard_get (GDK_SELECTION_CLIPBOARD);
    GtkEditable *editable = GTK_EDITABLE (calc.entry);

    if (gtk_editable_get_selection_bounds (editable, NULL, NULL))
        gtk_editable_copy_clipboard (editable);
    else
        gtk_clipboard_set_text (clipboard, gtk_entry_get_text (GTK_ENTRY (calc.entry)), -1);
}

static void on_paste_text (GtkClipboard *, const gchar *text, gpointer)
{
    if (!text)
        return;

    std::string clean;
    for (const char *p = text; *p; p++)
        if (!std::isspace ((unsigned char) *p))
            clean += *p;

    if (!clean.empty ())
    {
        gtk_entry_set_text (GTK_ENTRY (calc.entry), clean.c_str ());
        gtk_editable_set_position (GTK_EDITABLE (calc.entry), -1);
        calc.fresh_result = false;
    }
}

static void on_paste (GtkWidget *, gpointer)
{
    gtk_clipboard_request_text (gtk_clipboard_get (GDK_SELECTION_CLIPBOARD),
                                on_paste_text, NULL);
}

static void on_clear_history (GtkWidget *, gpointer)
{
    GList *rows = gtk_container_get_children (GTK_CONTAINER (calc.history_list));
    for (GList *item = rows; item; item = item->next)
        gtk_widget_destroy (GTK_WIDGET (item->data));
    g_list_free (rows);
}

static void on_quit (GtkWidget *, gpointer)
{
    gtk_widget_destroy (calc.window);
}

static void on_about (GtkWidget *, gpointer)
{
    GtkWidget *dialog = gtk_about_dialog_new ();
    gtk_about_dialog_set_program_name (GTK_ABOUT_DIALOG (dialog), "Calculator");
    gtk_about_dialog_set_version (GTK_ABOUT_DIALOG (dialog), "1.0");
    gtk_about_dialog_set_comments (GTK_ABOUT_DIALOG (dialog),
        "A port of MATE Calculator (mate-calc) into the 11 Shell tree. "
        "Basic and Advanced modes, DEG/RAD/GRAD, memory, history and the "
        "same expression rules as the original.");
    gtk_about_dialog_set_license_type (GTK_ABOUT_DIALOG (dialog), GTK_LICENSE_GPL_2_0);
    gtk_window_set_transient_for (GTK_WINDOW (dialog), GTK_WINDOW (calc.window));
    gtk_dialog_run (GTK_DIALOG (dialog));
    gtk_widget_destroy (dialog);
}

static GtkWidget *add_menu (GtkWidget *menu_bar, const char *label)
{
    GtkWidget *item = gtk_menu_item_new_with_mnemonic (label);
    GtkWidget *menu = gtk_menu_new ();
    gtk_menu_item_set_submenu (GTK_MENU_ITEM (item), menu);
    gtk_menu_shell_append (GTK_MENU_SHELL (menu_bar), item);
    return menu;
}

static GtkWidget *add_menu_item (GtkWidget *menu, const char *label, GCallback callback)
{
    GtkWidget *item = gtk_menu_item_new_with_mnemonic (label);
    gtk_menu_shell_append (GTK_MENU_SHELL (menu), item);
    if (callback)
        g_signal_connect (item, "activate", callback, NULL);
    return item;
}

static void install_css ()
{
    GtkCssProvider *provider = gtk_css_provider_new ();
    gtk_css_provider_load_from_data (provider,
        ".calc-display { font-size: 22px; font-weight: bold; }\n"
        ".calc-preview { font-size: 13px; color: #444444; }\n"
        ".calc-error { color: #a40000; }\n"
        ".calc-button { min-height: 30px; min-width: 38px; }\n"
        ".calc-equals { font-weight: bold; }\n"
        ".calc-memory { font-size: 11px; font-weight: bold; }\n",
        -1, NULL);

    gtk_style_context_add_provider_for_screen (gdk_screen_get_default (),
        GTK_STYLE_PROVIDER (provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref (provider);
}

int main (int argc, char *argv[])
{
    gtk_init (&argc, &argv);
    gtk_load_default_css ();
    install_css ();

    calc.window = gtk_window_new (GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title (GTK_WINDOW (calc.window), "Calculator");
    gtk_window_set_resizable (GTK_WINDOW (calc.window), FALSE);
    gtk_window_set_position (GTK_WINDOW (calc.window), GTK_WIN_POS_CENTER);
    g_signal_connect (calc.window, "destroy", G_CALLBACK (gtk_main_quit), NULL);

    GtkAccelGroup *accel = gtk_accel_group_new ();
    gtk_window_add_accel_group (GTK_WINDOW (calc.window), accel);

    GtkWidget *main_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);

    /* ---- menu bar ---- */
    GtkWidget *menu_bar = gtk_menu_bar_new ();
    gtk_box_pack_start (GTK_BOX (main_box), menu_bar, FALSE, FALSE, 0);

    GtkWidget *calculator_menu = add_menu (menu_bar, "_Calculator");
    GtkWidget *item;

    item = add_menu_item (calculator_menu, "_Copy", G_CALLBACK (on_copy));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_C,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    item = add_menu_item (calculator_menu, "_Paste", G_CALLBACK (on_paste));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_V,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    gtk_menu_shell_append (GTK_MENU_SHELL (calculator_menu),
                           gtk_separator_menu_item_new ());
    item = add_menu_item (calculator_menu, "Clear _History", G_CALLBACK (on_clear_history));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_Delete,
                                (GdkModifierType) (GDK_CONTROL_MASK | GDK_SHIFT_MASK),
                                GTK_ACCEL_VISIBLE);
    gtk_menu_shell_append (GTK_MENU_SHELL (calculator_menu),
                           gtk_separator_menu_item_new ());
    item = add_menu_item (calculator_menu, "_Quit", G_CALLBACK (on_quit));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_Q,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);

    GtkWidget *mode_menu = add_menu (menu_bar, "_Mode");
    calc.mode_basic_item = gtk_radio_menu_item_new_with_mnemonic (NULL, "_Basic");
    gtk_menu_shell_append (GTK_MENU_SHELL (mode_menu), calc.mode_basic_item);
    g_signal_connect (calc.mode_basic_item, "toggled",
                      G_CALLBACK (on_mode_toggled), GINT_TO_POINTER (0));
    gtk_widget_add_accelerator (calc.mode_basic_item, "activate", accel, GDK_KEY_1,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);

    calc.mode_advanced_item = gtk_radio_menu_item_new_with_mnemonic_from_widget (
        GTK_RADIO_MENU_ITEM (calc.mode_basic_item), "_Advanced");
    gtk_menu_shell_append (GTK_MENU_SHELL (mode_menu), calc.mode_advanced_item);
    g_signal_connect (calc.mode_advanced_item, "toggled",
                      G_CALLBACK (on_mode_toggled), GINT_TO_POINTER (1));
    gtk_widget_add_accelerator (calc.mode_advanced_item, "activate", accel, GDK_KEY_2,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    gtk_check_menu_item_set_active (GTK_CHECK_MENU_ITEM (calc.mode_basic_item), TRUE);

    GtkWidget *view_menu = add_menu (menu_bar, "_View");
    GtkWidget *history_item = gtk_check_menu_item_new_with_mnemonic ("_History");
    gtk_menu_shell_append (GTK_MENU_SHELL (view_menu), history_item);
    g_signal_connect (history_item, "toggled", G_CALLBACK (on_history_toggled), NULL);
    gtk_widget_add_accelerator (history_item, "activate", accel, GDK_KEY_H,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);

    GtkWidget *angle_menu = gtk_menu_item_new_with_mnemonic ("_Angle Unit");
    GtkWidget *angle_submenu = gtk_menu_new ();
    gtk_menu_item_set_submenu (GTK_MENU_ITEM (angle_menu), angle_submenu);
    gtk_menu_shell_append (GTK_MENU_SHELL (view_menu), angle_menu);

    struct { const char *label; int unit; } angle_items[] = {
        {"_Degrees", ANGLE_DEGREES},
        {"_Radians", ANGLE_RADIANS},
        {"_Gradians", ANGLE_GRADIANS},
    };
    GSList *angle_group = NULL;
    for (int i = 0; i < 3; i++)
    {
        GtkWidget *entry = gtk_radio_menu_item_new_with_mnemonic (angle_group,
                                                                  angle_items[i].label);
        angle_group = gtk_radio_menu_item_get_group (GTK_RADIO_MENU_ITEM (entry));
        gtk_menu_shell_append (GTK_MENU_SHELL (angle_submenu), entry);
        g_signal_connect (entry, "toggled", G_CALLBACK (on_angle_toggled),
                          GINT_TO_POINTER (angle_items[i].unit));
        if (i == 0)
            gtk_check_menu_item_set_active (GTK_CHECK_MENU_ITEM (entry), TRUE);
    }

    GtkWidget *help_menu = add_menu (menu_bar, "_Help");
    item = add_menu_item (help_menu, "_About", G_CALLBACK (on_about));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_F1, (GdkModifierType) 0,
                                GTK_ACCEL_VISIBLE);

    /* ---- display ---- */
    GtkWidget *display_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
    gtk_container_set_border_width (GTK_CONTAINER (display_box), 6);

    calc.entry = gtk_entry_new ();
    gtk_entry_set_alignment (GTK_ENTRY (calc.entry), 1.0f);
    gtk_entry_set_width_chars (GTK_ENTRY (calc.entry), 18);
    gtk_style_context_add_class (gtk_widget_get_style_context (calc.entry), "calc-display");
    g_signal_connect (calc.entry, "changed", G_CALLBACK (on_entry_changed), NULL);
    g_signal_connect (calc.entry, "activate", G_CALLBACK (on_entry_activate), NULL);
    g_signal_connect (calc.entry, "key-press-event",
                      G_CALLBACK (on_entry_key_press), NULL);
    gtk_box_pack_start (GTK_BOX (display_box), calc.entry, FALSE, FALSE, 0);

    GtkWidget *display_footer = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
    calc.memory_label = gtk_label_new ("");
    gtk_style_context_add_class (gtk_widget_get_style_context (calc.memory_label),
                                 "calc-memory");
    gtk_box_pack_start (GTK_BOX (display_footer), calc.memory_label, FALSE, FALSE, 4);

    calc.preview = gtk_label_new ("");
    gtk_label_set_xalign (GTK_LABEL (calc.preview), 1.0f);
    gtk_label_set_ellipsize (GTK_LABEL (calc.preview), PANGO_ELLIPSIZE_START);
    gtk_style_context_add_class (gtk_widget_get_style_context (calc.preview),
                                 "calc-preview");
    gtk_box_pack_end (GTK_BOX (display_footer), calc.preview, TRUE, TRUE, 4);
    gtk_box_pack_start (GTK_BOX (display_box), display_footer, FALSE, FALSE, 0);

    gtk_box_pack_start (GTK_BOX (main_box), display_box, FALSE, FALSE, 0);

    /* ---- history and buttons ---- */
    GtkWidget *content = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_pack_start (GTK_BOX (main_box), content, TRUE, TRUE, 0);

    calc.history_list = gtk_list_box_new ();
    gtk_list_box_set_selection_mode (GTK_LIST_BOX (calc.history_list),
                                     GTK_SELECTION_SINGLE);
    g_signal_connect (calc.history_list, "row-activated",
                      G_CALLBACK (on_history_row_activated), NULL);
    calc.history_scroll = gtk_scrolled_window_new (NULL, NULL);
    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (calc.history_scroll),
                                    GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request (calc.history_scroll, 170, -1);
    gtk_container_add (GTK_CONTAINER (calc.history_scroll), calc.history_list);
    gtk_box_pack_start (GTK_BOX (content), calc.history_scroll, FALSE, TRUE, 0);

    GtkWidget *button_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_set_border_width (GTK_CONTAINER (button_box), 6);
    gtk_box_pack_start (GTK_BOX (content), button_box, TRUE, TRUE, 0);

    calc.basic_grid = build_grid (basic_cells, 6);
    calc.advanced_grid = build_grid (advanced_cells, 7);
    gtk_box_pack_start (GTK_BOX (button_box), calc.basic_grid, TRUE, TRUE, 0);
    gtk_box_pack_start (GTK_BOX (button_box), calc.advanced_grid, TRUE, TRUE, 0);

    gtk_container_add (GTK_CONTAINER (calc.window), main_box);

    gtk_widget_show_all (calc.window);
    /* Both panes are realised above so that the Mode and View toggles only
     * have to flip their visibility later. */
    gtk_widget_hide (calc.advanced_grid);
    gtk_widget_hide (calc.history_scroll);
    gtk_widget_grab_focus (calc.entry);

    gtk_main ();
    return 0;
}
