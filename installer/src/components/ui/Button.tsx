import { Button as BaseButton } from "@base-ui/react/button";
import { cva, type VariantProps } from "class-variance-authority";
import type React from "react";
import { cn } from "../../lib/cn";
import "./AquaControls.css";

const buttonVariants = cva("aqua-button", {
  variants: {
    intent: {
      neutral: null,
      primary: "aqua-button-primary",
      danger: "aqua-button-danger",
    },
    size: {
      default: null,
      compact: "aqua-button-compact",
    },
  },
});

interface IButtonRootProps
  extends Omit<React.ComponentProps<typeof BaseButton>, "className">,
    VariantProps<typeof buttonVariants> {
  className?: string;
}

const ButtonRoot: React.FC<IButtonRootProps> = ({ className, intent, size, ...props }) => {
  return <BaseButton className={cn(buttonVariants({ intent, size }), className)} {...props} />;
};

export const Button = { Root: ButtonRoot, Label: "span" } as const;
